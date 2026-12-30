#include "handnet.h"

#include <sys/eventfd.h>
#include <unistd.h>
#include <utility>

#include "../core/log.h"
#include "../ui/app.h"
#include "fetch.h"
#include "scrobsend.h"

namespace fd {

HandFacts hand_facts(const App& app, const NetService* net, int64_t now, bool ring)
{
    HandFacts f;
    f.up = net && net->link_up() && !net->netoff();
    f.radio_ok = app.radio_possible() && !(net && net->netoff());
    f.storage = app.storage_shown();
    f.screen_on = app.screen_on();
    f.still = app.scrob_idle(now, 0);
    f.ring = ring;
    return f;
}

HandNet::Inbox::~Inbox()
{
    if (fd >= 0)
        ::close(fd);
}

HandNet::HandNet(const char* name, const HandOptions& o) : name_(name), o_(o), box_(std::make_shared<Inbox>())
{
    box_->fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

HandNet::~HandNet()
{
    drop();
    hold(false);
}

void HandNet::drain()
{
    uint64_t v;
    if (box_->fd >= 0) {
        ssize_t r = read(box_->fd, &v, sizeof v);
        (void)r;
    }
}

void HandNet::hold(bool on)
{
    if (held_ == on)
        return;
    held_ = on;
    if (o_.hold)
        o_.hold(on);
    if (o_.raise)
        o_.raise(on ? kScrobRingMs : 0);
}

void HandNet::drop()
{
    if (req_ && o_.net)
        o_.net->cancel(req_);
    req_ = 0;
    sink_.reset();
}

void HandNet::begin()
{
    drop();
    from_ = -1;
    reasked_ = false;
}

void HandNet::keep(bool on)
{
    kept_ = -1;
    hold(on);
}

bool HandNet::take(int64_t now, NetDone& d, std::shared_ptr<NetSink>& sink)
{
    for (;;) {
        {
            std::lock_guard<std::mutex> l(box_->mu);
            if (box_->done.empty())
                return false;
            d = std::move(box_->done.front());
            box_->done.pop_front();
        }
        if (!req_ || d.id != req_)
            continue;
        req_ = 0;
        sink = std::move(sink_);
        log_info("funeos: %s answer %s http %d, %llu bytes\n", name_, net_result_name(d.result), d.resp.status,
                 (unsigned long long)d.bytes);
        if (d.dated && !reasked_ && (!o_.net->clock().wants_sntp() || o_.net->time_waits(now - up_at_))) {
            reasked_ = true;
            sink.reset();
            continue;
        }
        return true;
    }
}

void HandNet::seen(int64_t now, const HandFacts& f)
{
    if (f.up && up_at_ < 0)
        up_at_ = now;
    else if (!f.up)
        up_at_ = -1;
    if (!f.up || f.ring)
        ring_from_ = -1;
    else if (ring_from_ < 0)
        ring_from_ = now;
}

void HandNet::rest(int64_t now, const HandFacts& f)
{
    if (held_ && kept_ < 0)
        kept_ = now;
    if (held_ && (now - kept_ >= kFindKeepMs || quiet_ || !f.screen_on || f.storage || !f.radio_ok))
        hold(false);
}

bool HandNet::off(const HandFacts& f) const
{
    return quiet_ || f.storage || !f.radio_ok || !o_.net || !o_.net->up() || o_.net->down();
}

HandNet::Go HandNet::ready(int64_t now, const HandFacts& f, bool busy)
{
    if (from_ < 0)
        from_ = now;
    hold(true);
    if (!f.up)
        return now - from_ >= kFindLinkMs ? Go::NoLink : Go::Wait;
    if (now - from_ >= kFindAskMs)
        return Go::Late;
    if (req_ || busy || !f.still)
        return Go::Wait;
    if (!f.ring && now - ring_from_ < kScrobRingWaitMs)
        return Go::Wait;
    return o_.net->time_waits(now - up_at_) ? Go::Wait : Go::Ready;
}

HandNet::Go HandNet::send(int64_t now, HttpRequest&& r, std::shared_ptr<NetSink> sink, uint64_t bytes)
{
    r.cls = NetClass::Api;
    r.prio = kPrioCatalog;
    r.max_idle_ms = kFetchConnIdleMs;
    r.total_ms = kFindRequestMs;
    return load(now, std::move(r), std::move(sink), bytes);
}

HandNet::Go HandNet::load(int64_t now, HttpRequest&& r, std::shared_ptr<NetSink> sink, uint64_t bytes)
{
    long need = (long)((bytes + (uint64_t)kFetchTlsBytes) >> 10) + 1;
    if (o_.room && o_.room() < need)
        return now - from_ >= kFindLinkMs ? Go::NoRoom : Go::Wait;
    r.log_hops = true;
    sink_ = std::move(sink);
    std::shared_ptr<Inbox> box = box_;
    req_ = o_.net->submit(std::move(r), sink_, [box](const NetDone& d) {
        {
            std::lock_guard<std::mutex> l(box->mu);
            box->done.push_back(d);
        }
        uint64_t one = 1;
        if (box->fd >= 0) {
            ssize_t n = ::write(box->fd, &one, sizeof one);
            (void)n;
        }
    });
    return Go::Ready;
}

}
