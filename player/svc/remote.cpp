#include "remote.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "../audio/src/decoder.h"
#include "proto.h"

namespace fd {

namespace sp = svcproto;

namespace {

uint32_t chunks_for(int64_t lo, int64_t limit)
{
    return limit > lo ? (uint32_t)((limit - lo + kRemoteChunk - 1) / kRemoteChunk) : 0;
}

int64_t trim_to(int64_t read_hi)
{
    int64_t keep = read_hi - (int64_t)kRemoteChunk;
    return keep > 0 ? keep - keep % kRemoteChunk : 0;
}

uint8_t* chunk_new() { return fa::chunk_pool().take(fa::ChunkOwner::Svc); }

bool format_of(uint8_t f, fa::Container& c)
{
    switch (f) {
    case sp::val::FORMAT::flac:
        c = fa::Container::Flac;
        return true;
    case sp::val::FORMAT::mp4:
        c = fa::Container::Mp4;
        return true;
    case sp::val::FORMAT::wav:
        c = fa::Container::Wav;
        return true;
    case sp::val::FORMAT::aiff:
        c = fa::Container::Aiff;
        return true;
    case sp::val::FORMAT::caf:
        c = fa::Container::Caf;
        return true;
    case sp::val::FORMAT::mp3:
        c = fa::Container::Mp3;
        return true;
    case sp::val::FORMAT::vorbis:
        c = fa::Container::Vorbis;
        return true;
    case sp::val::FORMAT::opus:
        c = fa::Container::Opus;
        return true;
    case sp::val::FORMAT::adts:
        c = fa::Container::Adts;
        return true;
    }
    return false;
}

uint8_t wire_role(fa::StreamRole r)
{
    return r == fa::StreamRole::Next ? sp::val::STREAM_ROLE::next : sp::val::STREAM_ROLE::heard;
}

bool fading(fa::StreamRole r) { return r == fa::StreamRole::Fade || r == fa::StreamRole::FadeIn; }

bool advertised(uint8_t f)
{
    for (uint8_t a : svc_formats())
        if (a == f)
            return true;
    return false;
}

void chunk_free(uint8_t* p) { fa::chunk_pool().give(fa::ChunkOwner::Svc, p); }

}

uint64_t remote_bytes() { return (uint64_t)fa::chunk_pool().mapped(fa::ChunkOwner::Svc) * kRemoteChunk; }

uint32_t remote_reserved() { return fa::chunk_pool().reserved(fa::ChunkOwner::Svc); }

RemoteRing::~RemoteRing() { drop_locked(); }

int64_t RemoteRing::cap_bytes() const
{
    uint32_t n = role == fa::StreamRole::Current ? kRemoteCurrentChunks
                 : fading(role)                  ? kRemoteFadeChunks
                                                 : kRemoteNextChunks;
    return (int64_t)n * kRemoteChunk;
}

fa::Ready RemoteRing::ready_locked(int64_t off, int64_t n) const
{
    if (changed)
        return fa::Ready::Changed;
    if (moved)
        return fa::Ready::Moved;
    int64_t end = size >= 0 ? size : ended ? hi : -1;
    if (end >= 0) {
        if (off >= end)
            return fa::Ready::End;
        n = std::min(n, end - off);
    }
    if (off < lo)
        return fa::Ready::Failed;
    if (off + n <= hi)
        return fa::Ready::Yes;
    if (off < hi && (hi - lo >= cap_bytes() || (clipped && !failed && hi >= limit && (!opened || !credit_due.load()))))
        return fa::Ready::Yes;
    return failed ? fa::Ready::Failed : fa::Ready::Wait;
}

void RemoteRing::drop_locked()
{
    for (uint8_t* c : chunks)
        chunk_free(c);
    chunks.clear();
    lo = hi = read_hi = credit_lo = limit = 0;
    reserve_locked();
    fills.clear();
    measured = 0;
    marked = false;
    mark_seg = 0;
    mark_at = 0;
}

void RemoteRing::stale_locked() { stale += std::max<int64_t>(0, limit - hi) + 2 * (int64_t)kRemoteChunk; }

void RemoteRing::reserve_locked()
{
    uint32_t n = chunks_for(lo, limit);
    if (limit > 0 && !failed && !ended)
        n = std::max(n, std::min(reserved, kRemoteFloorChunks));
    if (n < reserved) {
        fa::chunk_pool().release(fa::ChunkOwner::Svc, reserved - n);
        reserved = n;
    } else if (n > reserved) {
        reserved += fa::chunk_pool().reserve(fa::ChunkOwner::Svc, n - reserved);
    }
}

void RemoteRing::fail_locked()
{
    if (!failed)
        stale_locked();
    failed = true;
    limit = std::max(hi, lo);
    reserve_locked();
}

void RemoteRing::change_locked(uint32_t g)
{
    drop_locked();
    changed = true;
    seeking = seek_out = moved = false;
    gen = g;
}

void RemoteRing::trim_locked()
{
    int64_t to = trim_to(read_hi);
    bool moved_lo = false;
    while (lo < to && !chunks.empty()) {
        chunk_free(chunks.front());
        chunks.pop_front();
        lo += kRemoteChunk;
        moved_lo = true;
    }
    if (moved_lo)
        reserve_locked();
}

void RemoteRing::wake_locked()
{
    if (waker && ready_locked(want_off, want_n) != fa::Ready::Wait) {
        fa::Waker* w = waker;
        waker = nullptr;
        w->wake(fa::WakeData);
    }
}

RemoteSource::RemoteSource(std::shared_ptr<RemoteHub> hub, std::shared_ptr<RemoteRing> ring)
    : hub_(std::move(hub)), ring_(std::move(ring))
{
}

RemoteSource::~RemoteSource() { hub_->close(ring_->id); }

std::string RemoteSource::report() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->report;
}

int64_t RemoteSource::size() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->size >= 0 ? ring_->size : ring_->ended ? ring_->hi : -1;
}

static_assert(kRemoteCurrentChunks >= kRemoteNextChunks && kRemoteCurrentChunks >= kRemoteFadeChunks,
              "a current ring reaches furthest");

fa::Ready RemoteSource::ready_at(int64_t off, int64_t n)
{
    std::lock_guard<std::mutex> g(ring_->mu);
    const RemoteRing& r = *ring_;
    fa::Ready s = r.ready_locked(off, n);
    int64_t reach = r.lo + (int64_t)kRemoteCurrentChunks * kRemoteChunk;
    if (s != fa::Ready::Wait || r.timed || off < reach)
        return s;
    fprintf(stderr, "funeos: svc: %s stream %u: a read at %lld is past the ring's reach %lld to %lld: failed\n",
            hub_->id().c_str(), r.id, (long long)off, (long long)r.lo, (long long)reach);
    return fa::Ready::Failed;
}

int64_t RemoteSource::copy_at(void* dst, int64_t n, int64_t off)
{
    bool due = false;
    int64_t m = 0;
    {
        std::lock_guard<std::mutex> g(ring_->mu);
        RemoteRing& r = *ring_;
        if (r.moved || r.changed || n <= 0 || off < r.lo || off >= r.hi)
            return 0;
        m = std::min(n, r.hi - off);
        uint8_t* out = static_cast<uint8_t*>(dst);
        int64_t done = 0;
        while (done < m) {
            int64_t at = off + done - r.lo;
            size_t k = (size_t)(at / kRemoteChunk);
            int64_t in = at % kRemoteChunk;
            int64_t take = std::min<int64_t>(m - done, kRemoteChunk - in);
            memcpy(out + done, r.chunks[k] + in, (size_t)take);
            done += take;
        }
        r.read_hi = std::max(r.read_hi, off + m);
        r.trim_locked();
        if ((r.lo - r.credit_lo >= r.cap_bytes() / 4 || (r.clipped && r.lo > r.credit_lo)) &&
            !r.credit_due.exchange(true))
            due = true;
    }
    if (due)
        hub_->credit_soon();
    return m;
}

void RemoteSource::want_at(int64_t off, int64_t n, fa::Waker* w)
{
    std::lock_guard<std::mutex> g(ring_->mu);
    ring_->waker = w;
    ring_->want_off = off;
    ring_->want_n = n;
    ring_->wake_locked();
}

bool RemoteSource::in_window(int64_t off) const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->moved || ring_->changed || (off >= ring_->lo && off <= ring_->lo + ring_->cap_bytes());
}

bool RemoteSource::timed() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->timed;
}

uint64_t RemoteSource::ahead() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return pos_ >= ring_->lo && pos_ < ring_->hi ? (uint64_t)(ring_->hi - pos_) : 0;
}

bool RemoteSource::full() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    const RemoteRing& r = *ring_;
    return r.hi - r.lo >= r.cap_bytes() || (r.limit > r.lo && r.hi >= r.limit && !r.credit_due.load()) ||
           r.ended || (r.size >= 0 && r.hi >= r.size);
}

uint32_t RemoteSource::rate() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->measured;
}

int64_t RemoteSource::seek_ms(uint32_t ms)
{
    {
        std::lock_guard<std::mutex> g(ring_->mu);
        RemoteRing& r = *ring_;
        if (!r.timed)
            return -1;
        if (r.changed) {
            abort();
            return -1;
        }
        r.stale_locked();
        r.drop_locked();
        r.ended = r.failed = r.moved = false;
        r.size = -1;
        r.start = 0;
        r.seeking = true;
        r.seek_to = ms;
    }
    pos_ = 0;
    hub_->post_seek(*ring_);
    return 0;
}

size_t RemoteSource::fill_points() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->fills.size();
}

uint64_t RemoteSource::start_frame() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->start;
}

uint64_t RemoteSource::length_frames() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->length;
}

uint64_t RemoteSource::delay_frames() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->delay;
}

bool RemoteSource::failed() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->failed;
}

bool RemoteSource::window_readable(uint64_t& lo, uint64_t at, uint64_t& hi) const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    const RemoteRing& r = *ring_;
    if (r.failed || r.moved || r.changed || r.timed || (r.size < 0 && !r.ended))
        return false;
    int64_t from = std::max((int64_t)lo, trim_to(std::max(r.read_hi, (int64_t)hi)));
    if (r.lo > from || from > (int64_t)at)
        return false;
    lo = (uint64_t)from;
    return (int64_t)hi <= r.hi || waiter();
}

bool RemoteSource::container_ok(fa::Container c) const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    fa::Container want;
    return advertised(ring_->format) && format_of(ring_->format, want) && c == want;
}

uint32_t RemoteSource::declared_rate() const
{
    std::lock_guard<std::mutex> g(ring_->mu);
    return ring_->rate;
}

void RemoteSource::set_role(fa::StreamRole role)
{
    bool due = false;
    {
        std::lock_guard<std::mutex> g(ring_->mu);
        RemoteRing& r = *ring_;
        int64_t before = r.cap_bytes();
        r.role = role;
        if (r.cap_bytes() > before && !r.credit_due.exchange(true))
            due = true;
    }
    hub_->post_role(*ring_);
    if (due)
        hub_->credit_soon();
}

RemoteHub::RemoteHub(std::string id) : id_(std::move(id)) {}

RemoteHub::~RemoteHub() = default;

std::shared_ptr<fa::StreamSource> RemoteHub::open(const std::string& path, fa::StreamSource* replaces)
{
    auto ring = std::make_shared<RemoteRing>();
    const RemoteSource* was = dynamic_cast<const RemoteSource*>(replaces);
    if (was && was->hub() == this) {
        ring->report = was->report();
        close(was->stream_id());
    }
    {
        std::lock_guard<std::mutex> g(mu_);
        ring->id = ++next_ ? next_ : ++next_;
        ring->path = path;
        rings_[ring->id] = ring;
        stat_.opens++;
        std::lock_guard<std::mutex> rg(ring->mu);
        if (off_) {
            off_locked(*ring);
        } else if (failed_) {
            fail(*ring);
            ring->wake_locked();
        } else {
            ring->held = holding_;
            if (attached_ && !holding_)
                open_locked(*ring);
        }
    }
    call(notify_);
    return std::make_shared<RemoteSource>(shared_from_this(), ring);
}

bool RemoteHub::send_locked(uint8_t type, const LinkWriter& w)
{
    if (!attached_ || !send_)
        return false;
    return send_(svc_packet(type, 0, 0, w));
}

void RemoteHub::open_locked(RemoteRing& r)
{
    if (r.held || (resting_ && !r.ever))
        return;
    namespace t = sp::tag::OPEN;
    r.resume = r.ever && !r.seeking && !r.seeked && r.hi > 0;
    LinkWriter w;
    w.u32(t::stream, r.id).str(t::path, r.path).u32(t::atMs, 0);
    if (r.resume)
        w.u64(t::resume, (uint64_t)r.hi).bytes(t::identity, r.identity.data(), r.identity.size());
    if (r.resume && r.marked && (feats_ >> sp::feature::marks & 1))
        w.u32(t::resumeSegment, r.mark_seg).u64(t::resumeSegmentAt, r.mark_at);
    if (feats_ >> sp::feature::role & 1) {
        r.wire = wire_role(r.role);
        w.u8(t::role, r.wire);
    }
    if (!r.report.empty())
        w.bytes(t::report, r.report.data(), r.report.size());
    r.asked = true;
    r.opened = false;
    r.seek_out = false;
    send_locked(sp::msg::OPEN, w);
}

void RemoteHub::credit_locked(RemoteRing& r, bool force)
{
    r.credit_due = false;
    if (!attached_ || !r.opened || r.seeking || r.moved || r.changed || r.ended || r.failed) {
        r.credit_lo = r.lo;
        return;
    }
    int64_t span = r.size >= 0 ? std::min<int64_t>(r.cap_bytes(), std::max<int64_t>(0, r.size - r.lo)) : r.cap_bytes();
    uint32_t want = chunks_for(r.lo, r.lo + span);
    if (want > r.reserved)
        r.reserved += fa::chunk_pool().reserve(fa::ChunkOwner::Svc, want - r.reserved, r.reserved, kRemoteFloorChunks);
    int64_t room = (int64_t)r.reserved * kRemoteChunk;
    r.clipped = room < span;
    int64_t to = std::max(r.limit, r.lo + std::min<int64_t>(span, room));
    if (to <= r.limit && !force) {
        r.credit_lo = r.lo;
        r.reserve_locked();
        return;
    }
    r.limit = to;
    r.reserve_locked();
    r.credit_lo = r.lo;
    namespace t = sp::tag::CREDIT;
    LinkWriter w;
    w.u32(t::stream, r.id).u32(t::gen, r.gen).u64(t::limit, (uint64_t)r.limit);
    send_locked(sp::msg::CREDIT, w);
    stat_.credits++;
}

void RemoteHub::attach(Send send, const void* owner, uint64_t feats)
{
    std::lock_guard<std::mutex> g(mu_);
    send_ = std::move(send);
    attached_ = true;
    failed_ = false;
    owner_ = owner;
    feats_ = feats;
    tombs_.clear();
    unknown_ = 2 * (int64_t)kRemoteChunk;
    told_ = false;
    for (auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        if ((e.second->ended && !e.second->seeking) || e.second->failed || e.second->changed || e.second->held)
            continue;
        if (e.second->ever)
            stat_.restarts++;
        open_locked(*e.second);
    }
}

void RemoteHub::detach()
{
    std::lock_guard<std::mutex> g(mu_);
    attached_ = false;
    owner_ = nullptr;
    send_ = nullptr;
    feats_ = 0;
    for (auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        e.second->asked = e.second->opened = e.second->seek_out = false;
    }
}

void RemoteHub::set_off(bool on)
{
    std::lock_guard<std::mutex> g(mu_);
    off_ = on;
    if (!on)
        return;
    for (auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        off_locked(*e.second);
    }
}

void RemoteHub::set_failed(bool on)
{
    std::lock_guard<std::mutex> g(mu_);
    failed_ = on;
    if (!on)
        return;
    for (auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        fail(*e.second);
        e.second->wake_locked();
    }
}

void RemoteHub::exempt_all(int64_t now_ms)
{
    std::lock_guard<std::mutex> g(mu_);
    for (auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        if (!e.second->changed && !e.second->failed && !e.second->ended)
            e.second->exempt_until = now_ms + sp::changedWindowMs;
    }
}

void RemoteHub::off_locked(RemoteRing& r)
{
    fail(r);
    r.drop_locked();
    r.ended = r.changed = false;
    r.wake_locked();
}

void RemoteHub::post_seek(RemoteRing& r)
{
    std::lock_guard<std::mutex> g(mu_);
    std::lock_guard<std::mutex> rg(r.mu);
    stat_.seeks++;
    if (off_ || failed_) {
        off_locked(r);
        return;
    }
    if (attached_ && r.seeking && !r.opened && !r.asked) {
        open_locked(r);
        return;
    }
    if (!attached_ || !r.opened || !r.seeking)
        return;
    r.want_gen = (r.seek_out ? r.want_gen : r.gen) + 1;
    r.seek_out = true;
    namespace t = sp::tag::SEEK;
    LinkWriter w;
    w.u32(t::stream, r.id).u32(t::ms, r.seek_to).u32(t::gen, r.want_gen);
    send_locked(sp::msg::SEEK, w);
}

void RemoteHub::post_role(RemoteRing& r)
{
    std::lock_guard<std::mutex> g(mu_);
    std::lock_guard<std::mutex> rg(r.mu);
    uint8_t role = wire_role(r.role);
    if (!attached_ || !(feats_ >> sp::feature::role & 1) || !(r.asked || r.opened) || role == r.wire)
        return;
    r.wire = role;
    namespace t = sp::tag::ROLE;
    LinkWriter w;
    w.u32(t::stream, r.id).u8(t::role, role);
    send_locked(sp::msg::ROLE, w);
}

void RemoteHub::close(uint32_t stream)
{
    bool clipped = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        auto it = rings_.find(stream);
        if (it == rings_.end())
            return;
        std::shared_ptr<RemoteRing> r = it->second;
        rings_.erase(it);
        stat_.closes++;
        std::lock_guard<std::mutex> rg(r->mu);
        r->waker = nullptr;
        if (attached_ && (r->asked || r->opened)) {
            r->stale_locked();
            tombs_.push_back({stream, r->stale});
            if (tombs_.size() > kRemoteTombs)
                tombs_.pop_front();
            LinkWriter w;
            w.u32(sp::tag::CLOSE::stream, stream);
            send_locked(sp::msg::CLOSE, w);
        }
        r->drop_locked();
        clipped = clipped_locked();
    }
    call(notify_);
    if (clipped)
        credit_soon();
}

bool RemoteHub::clipped_locked() const
{
    for (const auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        if (e.second->clipped)
            return true;
    }
    return false;
}

size_t RemoteHub::live() const
{
    std::lock_guard<std::mutex> g(mu_);
    return rings_.size();
}

bool RemoteHub::starved(bool bulk) const
{
    std::lock_guard<std::mutex> g(mu_);
    for (const auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        const RemoteRing& r = *e.second;
        bool lead = r.role == fa::StreamRole::Current || fading(r.role);
        if (!lead || !(r.asked || r.opened) || r.failed || r.changed || r.ended || (r.size >= 0 && r.hi >= r.size))
            continue;
        int64_t held = std::max<int64_t>(0, r.hi - r.read_hi), cap = r.cap_bytes();
        if (held * 4 < cap || (bulk && held * 2 <= cap))
            return true;
    }
    return false;
}

void RemoteHub::hold(bool on)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        if (holding_ == on)
            return;
        holding_ = on;
        if (!on)
            for (auto& e : rings_) {
                std::lock_guard<std::mutex> rg(e.second->mu);
                if (!e.second->held)
                    continue;
                e.second->held = false;
                if (attached_ && !e.second->asked)
                    open_locked(*e.second);
            }
    }
    fa::hold_stream(prefix(), on);
    call(notify_);
}

void RemoteHub::rest(bool on)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        if (resting_ == on)
            return;
        resting_ = on;
        for (auto& e : rings_) {
            std::lock_guard<std::mutex> rg(e.second->mu);
            const RemoteRing& r = *e.second;
            if (!on && attached_ && !r.ever && !r.asked && !r.failed)
                open_locked(*e.second);
        }
    }
    call(notify_);
}

bool RemoteHub::holding() const
{
    std::lock_guard<std::mutex> g(mu_);
    return holding_;
}

size_t RemoteHub::wanting() const
{
    std::lock_guard<std::mutex> g(mu_);
    size_t n = 0;
    for (const auto& e : rings_) {
        std::lock_guard<std::mutex> rg(e.second->mu);
        const RemoteRing& r = *e.second;
        n += !r.held && (r.ever || !resting_) && (!r.ended || r.seeking) && !r.failed && !r.changed;
    }
    return n;
}

RemoteStat RemoteHub::stat() const
{
    std::lock_guard<std::mutex> g(mu_);
    return stat_;
}

void RemoteHub::tick()
{
    std::lock_guard<std::mutex> g(mu_);
    for (auto& e : rings_) {
        RemoteRing& r = *e.second;
        std::lock_guard<std::mutex> rg(r.mu);
        if (!r.credit_due.load() && !r.clipped)
            continue;
        credit_locked(r, false);
        r.wake_locked();
    }
}

SvcFault RemoteHub::handle(const SvcMessage& m, int64_t now_ms, const void* owner)
{
    std::string report;
    SvcFault f;
    {
        std::lock_guard<std::mutex> g(mu_);
        f = handle_locked(m, now_ms, owner, report);
    }
    if (!report.empty()) {
        std::lock_guard<std::mutex> g(fn_mu_);
        if (report_)
            report_((uint32_t)m.body.u("stream"), report);
    }
    return f;
}

SvcFault RemoteHub::handle_locked(const SvcMessage& m, int64_t now_ms, const void* owner, std::string& report)
{
    uint32_t id = (uint32_t)m.body.u("stream");
    auto it = rings_.find(id);
    if (!attached_ || owner != owner_) {
        stat_.dropped++;
        return SvcFault::None;
    }
    if (it == rings_.end()) {
        const LinkField* d = m.frame.type == sp::msg::DATA ? m.body.get("bytes") : nullptr;
        int64_t cost = d ? (int64_t)d->s.size() : kRemoteStaleMsg;
        auto t = std::find_if(tombs_.begin(), tombs_.end(), [&](const std::pair<uint32_t, int64_t>& e) {
            return e.first == id;
        });
        stat_.dropped++;
        if (spend(t != tombs_.end() ? t->second : unknown_, cost))
            return SvcFault::None;
        stat_.faults++;
        if (!told_)
            fprintf(stderr, "funeos: svc: %s stream %u: unasked, past its stale budget\n", id_.c_str(), id);
        told_ = true;
        return SvcFault::Unasked;
    }
    RemoteRing& r = *it->second;
    std::lock_guard<std::mutex> rg(r.mu);
    if (off_) {
        const LinkField* d = m.frame.type == sp::msg::DATA ? m.body.get("bytes") : nullptr;
        stat_.dropped++;
        return spend(r.stale, d ? (int64_t)d->s.size() : kRemoteStaleMsg) ? SvcFault::None : SvcFault::Value;
    }
    SvcFault f = SvcFault::None;
    switch (m.frame.type) {
    case sp::msg::OPENED:
        f = opened(r, m.body);
        if (f == SvcFault::None && m.body.has("report")) {
            r.report = m.body.str("report");
            report = r.report;
        }
        break;
    case sp::msg::DATA:
        f = data(r, m.body, now_ms);
        break;
    case sp::msg::SEEKED:
        f = seeked(r, m.body);
        break;
    case sp::msg::END:
        f = ended(r, m.body, now_ms);
        break;
    default:
        return SvcFault::Direction;
    }
    if (f != SvcFault::None) {
        fail(r);
        stat_.faults++;
        fprintf(stderr, "funeos: svc: %s stream %u: %s in %s\n", id_.c_str(), r.id, svc_fault_name(f),
                link_msg(kSvcTable, m.frame.type) ? link_msg(kSvcTable, m.frame.type)->name : "?");
    }
    r.wake_locked();
    return f;
}

void RemoteHub::fail(RemoteRing& r)
{
    if (!r.failed)
        stat_.failed++;
    r.moved = false;
    r.fail_locked();
}

bool RemoteHub::change_ok(int64_t now_ms)
{
    while (!changes_.empty() && now_ms - changes_.front() >= sp::changedWindowMs)
        changes_.pop_front();
    if ((int64_t)changes_.size() >= sp::changedMax)
        return false;
    changes_.push_back(now_ms);
    return true;
}

bool RemoteHub::spend(int64_t& budget, int64_t cost)
{
    budget -= std::max<int64_t>(cost, 1);
    return budget >= 0;
}

SvcFault RemoteHub::opened(RemoteRing& r, const LinkBody& b)
{
    if (!r.asked || !b.has("gen"))
        return SvcFault::Unasked;
    r.asked = false;
    r.opened = true;
    uint32_t gen = (uint32_t)b.u("gen");
    int64_t size = b.has("size") ? (int64_t)b.u("size") : -1;
    std::string ident = b.str("identity");
    bool timed = b.u("timed") != 0;
    uint64_t rate = b.u("rate");
    fa::Container c;
    if (!b.has("format") || !advertised((uint8_t)b.u("format")) || !format_of((uint8_t)b.u("format"), c))
        return SvcFault::Value;
    if (timed && !timed_ok_)
        return SvcFault::Value;
    uint8_t format = (uint8_t)b.u("format");
    uint64_t length = b.u("lengthSamples"), delay = b.u("delay");
    bool same = timed == r.timed && (uint32_t)rate == r.rate && format == r.format && delay == r.delay &&
                length == r.length;
    bool resume = r.resume;
    r.resume = false;
    if (resume && ident == r.identity && size == r.size && same) {
        r.gen = gen;
        stat_.resumes++;
        credit_locked(r, true);
        return SvcFault::None;
    }
    if (resume || (r.ever && r.seeked && !r.seeking)) {
        r.drop_locked();
        r.stale += 2 * (int64_t)kRemoteChunk;
        r.gen = gen;
        r.identity = ident;
        if (!r.timed) {
            fail(r);
        } else if (same) {
            r.size = size;
            r.moved = true;
        } else {
            r.change_locked(gen);
            stat_.changes++;
        }
        return SvcFault::None;
    }
    if (r.ever && !same) {
        r.identity = ident;
        if (r.timed) {
            r.change_locked(gen);
            stat_.changes++;
        } else {
            r.gen = gen;
            fail(r);
        }
        return SvcFault::None;
    }
    r.gen = gen;
    r.ever = true;
    r.size = size;
    r.timed = timed;
    r.length = length;
    r.rate = (uint32_t)rate;
    r.format = format;
    r.delay = delay;
    r.identity = ident;
    if (r.seeking) {
        r.want_gen = gen + 1;
        r.seek_out = true;
        namespace t = sp::tag::SEEK;
        LinkWriter w;
        w.u32(t::stream, r.id).u32(t::ms, r.seek_to).u32(t::gen, r.want_gen);
        send_locked(sp::msg::SEEK, w);
        return SvcFault::None;
    }
    credit_locked(r, true);
    return SvcFault::None;
}

SvcFault RemoteHub::data(RemoteRing& r, const LinkBody& b, int64_t now_ms)
{
    uint32_t gen = (uint32_t)b.u("gen");
    if (!r.opened)
        return SvcFault::Unasked;
    const LinkField* d = b.get("bytes");
    int64_t n = d ? (int64_t)d->s.size() : 0;
    if (gen < r.gen || r.failed || r.changed || (r.seeking && gen == r.gen) || (r.moved && gen == r.gen)) {
        stat_.dropped++;
        return spend(r.stale, n) ? SvcFault::None : SvcFault::Value;
    }
    if (gen != r.gen || r.seeking || r.ended)
        return SvcFault::Value;
    int64_t off = (int64_t)b.u("offset");
    if (off != r.hi || off + n > r.limit || (r.size >= 0 && off + n > r.size))
        return SvcFault::Value;
    bool mark = b.has("segment");
    uint32_t seg = (uint32_t)b.u("segment");
    uint64_t seg_at = b.u("segmentAt");
    if (mark != b.has("segmentAt") ||
        (mark && (!(feats_ >> sp::feature::marks & 1) || seg_at < (uint64_t)off || seg_at >= (uint64_t)(off + n) ||
                  (r.marked && seg <= r.mark_seg))))
        return SvcFault::Value;
    int64_t done = 0;
    while (done < n) {
        int64_t at = r.hi - r.lo;
        size_t k = (size_t)(at / kRemoteChunk);
        while (k >= r.chunks.size()) {
            uint8_t* c = chunk_new();
            if (!c) {
                stat_.misses++;
                fail(r);
                return SvcFault::None;
            }
            r.chunks.push_back(c);
        }
        int64_t in = at % kRemoteChunk;
        int64_t take = std::min<int64_t>(n - done, kRemoteChunk - in);
        memcpy(r.chunks[k] + in, d->s.data() + done, (size_t)take);
        done += take;
        r.hi += take;
    }
    if (mark) {
        r.marked = true;
        r.mark_seg = seg;
        r.mark_at = seg_at;
    }
    if (r.fills.empty() || now_ms - r.fills.back().first >= kRemoteFillMs)
        r.fills.push_back({now_ms, r.hi});
    else
        r.fills.back().second = r.hi;
    while (r.fills.size() > 2 && now_ms - r.fills[1].first >= kRemoteRateMs)
        r.fills.pop_front();
    int64_t span = now_ms - r.fills.front().first;
    if (span >= 1000)
        r.measured = (uint32_t)std::min<int64_t>(UINT32_MAX, (r.hi - r.fills.front().second) * 1000 / span);
    return SvcFault::None;
}

SvcFault RemoteHub::seeked(RemoteRing& r, const LinkBody& b)
{
    uint32_t gen = (uint32_t)b.u("gen");
    if (r.changed || (r.seek_out && gen < r.want_gen) || (!r.seek_out && gen <= r.gen)) {
        stat_.dropped++;
        return spend(r.stale, kRemoteStaleMsg) ? SvcFault::None : SvcFault::Value;
    }
    if (!r.seek_out || gen != r.want_gen)
        return SvcFault::Value;
    uint64_t start = b.u("startSample");
    uint64_t want = (uint64_t)r.seek_to * r.rate / 1000;
    if ((r.length && start > r.length) || start > want || want - start > (uint64_t)fa::kTimedSlackMs * r.rate / 1000)
        return SvcFault::Value;
    r.gen = gen;
    r.seeking = r.seek_out = false;
    r.seeked = true;
    r.start = start;
    credit_locked(r, true);
    return SvcFault::None;
}

SvcFault RemoteHub::ended(RemoteRing& r, const LinkBody& b, int64_t now_ms)
{
    namespace v = sp::val::END_STATUS;
    uint32_t gen = (uint32_t)b.u("gen");
    uint64_t status = b.u("status");
    if (!r.opened && r.asked && status != v::ok) {
        r.asked = false;
        fail(r);
        return SvcFault::None;
    }
    if (!r.opened)
        return SvcFault::Unasked;
    uint32_t at = r.seek_out ? r.want_gen : r.gen;
    bool here = gen == at && !r.seek_out;
    if (r.changed || r.failed || (r.seeking && !r.seek_out) || gen < at ||
        (here && r.moved && status != v::changed) || (here && r.ended && status == v::changed)) {
        stat_.dropped++;
        return spend(r.stale, kRemoteStaleMsg) ? SvcFault::None : SvcFault::Value;
    }
    if (gen != at || (r.seek_out && status == v::ok) || (status == v::changed && !r.timed))
        return SvcFault::Value;
    bool exempt = now_ms < r.exempt_until;
    r.exempt_until = 0;
    if (status == v::changed && (exempt || change_ok(now_ms))) {
        if (exempt)
            stat_.exempt++;
        r.change_locked(gen);
        stat_.changes++;
        return SvcFault::None;
    }
    if (status != v::ok) {
        if (r.seek_out) {
            r.seeking = r.seek_out = false;
            r.gen = gen;
        }
        fail(r);
        return SvcFault::None;
    }
    if (r.size >= 0 && r.hi != r.size)
        return SvcFault::Value;
    if (!r.ended)
        r.stale_locked();
    r.ended = true;
    r.size = r.hi;
    r.limit = r.hi;
    r.reserve_locked();
    return SvcFault::None;
}

}
