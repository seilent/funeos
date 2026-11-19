#include "events.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>

#include "../lib/util.h"
#include "manifest.h"
#include "proto.h"

namespace fd {

namespace {

namespace sp = svcproto;

constexpr char kMagic[4] = {'F', 'D', 'S', 'E'};
constexpr size_t kHead = 12;
constexpr uint32_t kVersion = 2;

void put(std::vector<uint8_t>& o, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        o.push_back((uint8_t)(v >> (8 * i)));
}

void put_text(std::vector<uint8_t>& o, const std::string& s)
{
    o.push_back((uint8_t)s.size());
    o.insert(o.end(), s.begin(), s.end());
}

uint64_t get(const uint8_t* p, int n)
{
    uint64_t v = 0;
    for (int i = n; i-- > 0;)
        v = v << 8 | p[i];
    return v;
}

struct Reader {
    const uint8_t* p;
    size_t n, at = 0;
    bool ok = true;
    uint64_t num(int k)
    {
        if (!ok || at + (size_t)k > n) {
            ok = false;
            return 0;
        }
        uint64_t v = get(p + at, k);
        at += (size_t)k;
        return v;
    }
    std::string text(size_t cap)
    {
        size_t k = (size_t)num(1);
        if (!ok || k > cap || at + k > n) {
            ok = false;
            return std::string();
        }
        std::string s((const char*)p + at, k);
        at += k;
        return s;
    }
};

void record(std::vector<uint8_t>& o, const std::string& id, const SvcEvent& e)
{
    size_t at = o.size();
    put(o, 0, 2);
    put_text(o, id);
    o.insert(o.end(), e.play.begin(), e.play.end());
    put(o, e.seq, 4);
    put(o, e.key, 8);
    o.push_back(e.stamped ? 1 : 0);
    put(o, e.boot, 8);
    put(o, (uint64_t)e.start_at, 8);
    put(o, e.start_ms, 4);
    put(o, (uint64_t)e.end_at, 8);
    put(o, e.end_ms, 4);
    o.push_back((uint8_t)std::min<uint32_t>(e.tries, 255));
    put_text(o, e.context);
    put_text(o, e.report);
    o.push_back((uint8_t)e.actions.size());
    for (const SvcPlayAction& a : e.actions) {
        put(o, (uint64_t)a.at, 8);
        put(o, a.ms, 4);
        o.push_back(a.start ? 1 : 0);
    }
    size_t n = o.size() - at - 2 + 4;
    o[at] = (uint8_t)n;
    o[at + 1] = (uint8_t)(n >> 8);
    put(o, crc32(o.data() + at, o.size() - at), 4);
}

size_t record_size(const std::string& id, const SvcEvent& e)
{
    return 2 + 1 + id.size() + kSvcPlayIdBytes + 4 + 8 + 1 + 8 + 8 + 4 + 8 + 4 + 1 + 1 + e.context.size() + 1 +
           e.report.size() + 1 + e.actions.size() * 13 + 4;
}

bool parse(const uint8_t* p, size_t n, std::string& id, SvcEvent& e)
{
    Reader r{p, n};
    id = r.text(12);
    if (r.ok && r.at + kSvcPlayIdBytes <= n) {
        e.play.assign((const char*)p + r.at, kSvcPlayIdBytes);
        r.at += kSvcPlayIdBytes;
    } else {
        r.ok = false;
    }
    e.seq = (uint32_t)r.num(4);
    e.key = r.num(8);
    e.stamped = r.num(1) & 1;
    e.boot = r.num(8);
    e.start_at = (int64_t)r.num(8);
    e.start_ms = (uint32_t)r.num(4);
    e.end_at = (int64_t)r.num(8);
    e.end_ms = (uint32_t)r.num(4);
    e.tries = (uint32_t)r.num(1);
    e.context = r.text(kSvcPlayContext);
    e.report = r.text(kSvcPlayReport);
    size_t k = (size_t)r.num(1);
    if (k > kSvcPlayActions)
        r.ok = false;
    for (size_t i = 0; r.ok && i < k; i++) {
        SvcPlayAction a;
        a.at = (int64_t)r.num(8);
        a.ms = (uint32_t)r.num(4);
        a.start = r.num(1) & 1;
        e.actions.push_back(a);
    }
    return r.ok && svc_id_ok(id);
}

int64_t wait_ms(int64_t base, uint32_t waits, uint32_t retry_ms)
{
    int64_t step = base << std::min<uint32_t>(waits, 6);
    return std::max(std::min<int64_t>(retry_ms, kSvcPlayRetryMaxMs), std::min(step, kSvcPlayWaitMaxMs));
}

}

void svc_event_stamp(SvcEvent& e, int64_t offset_ms)
{
    e.stamped = true;
    e.boot = 0;
    e.start_at += offset_ms;
    e.end_at += offset_ms;
    for (SvcPlayAction& a : e.actions)
        a.at += offset_ms;
}

bool SvcEvents::load(const std::string& path, uint64_t boot)
{
    path_ = path;
    recs_.clear();
    bytes_ = 0;
    seq_ = 0;
    dirty_ = false;
    std::vector<uint8_t> b;
    if (!read_file(path, b, kSvcEventsRead) || b.size() < kHead || memcmp(b.data(), kMagic, 4))
        return false;
    uint32_t v = (uint32_t)get(b.data() + 4, 4);
    if (v == 1) {
        fprintf(stderr, "funeos: svc: events.bin version 1, read as empty\n");
        return false;
    }
    if (v != kVersion) {
        std::string aside = path + ".v" + std::to_string(v);
        bool moved = ::rename(path.c_str(), aside.c_str()) == 0;
        fprintf(stderr, "funeos: svc: events.bin version %u, %s\n", v, moved ? "moved aside" : "not moved aside");
        return false;
    }
    seq_ = (uint32_t)get(b.data() + 8, 4);
    size_t at = kHead, others = 0, bad = 0;
    while (at + 2 <= b.size()) {
        size_t n = (size_t)get(b.data() + at, 2);
        if (n < 4 || at + 2 + n > b.size())
            break;
        const uint8_t* p = b.data() + at;
        Rec r;
        if (get(p + 2 + n - 4, 4) != crc32(p, 2 + n - 4) || !parse(p + 2, n - 4, r.id, r.e)) {
            bad++;
        } else if (!r.e.stamped && (!boot || r.e.boot != boot)) {
            others++;
        } else {
            r.bytes = record_size(r.id, r.e);
            bytes_ += r.bytes;
            recs_.push_back(std::move(r));
        }
        at += 2 + n;
    }
    if (bad)
        fprintf(stderr, "funeos: svc: %zu play events with a bad crc skipped\n", bad);
    if (others)
        fprintf(stderr, "funeos: svc: %zu unstamped play events of another boot dropped\n", others);
    fit();
    return true;
}

void SvcEvents::fit()
{
    size_t n = 0;
    while (!recs_.empty() && bytes_ + kHead > kSvcEventsRam) {
        bytes_ -= recs_.front().bytes;
        recs_.erase(recs_.begin());
        n++;
    }
    if (!n)
        return;
    dropped_ += (uint32_t)n;
    dirty_ = true;
    fprintf(stderr, "funeos: svc: play events past %zu KiB, %zu oldest dropped\n", kSvcEventsRam >> 10, n);
}

std::vector<uint8_t> SvcEvents::encode() const
{
    std::vector<uint8_t> o(kMagic, kMagic + 4);
    put(o, kVersion, 4);
    put(o, seq_, 4);
    for (const Rec& r : recs_)
        if (r.e.stamped || r.e.boot)
            record(o, r.id, r.e);
    return o;
}

bool SvcEvents::save()
{
    std::vector<uint8_t> o = encode();
    dirty_ = false;
    return !path_.empty() && write_atomic(path_, o.data(), o.size(), path_ + ".tmp", 0600);
}

uint32_t SvcEvents::add(const std::string& id, SvcEvent e)
{
    if (!++seq_)
        ++seq_;
    e.seq = seq_;
    e.play.resize(kSvcPlayIdBytes);
    if (e.context.size() > kSvcPlayContext)
        e.context.clear();
    if (e.report.size() > kSvcPlayReport)
        e.report.clear();
    if (e.actions.size() > kSvcPlayActions)
        e.actions.resize(kSvcPlayActions);
    Rec r;
    r.id = id;
    r.e = std::move(e);
    r.bytes = record_size(r.id, r.e);
    bytes_ += r.bytes;
    recs_.push_back(std::move(r));
    dirty_ = true;
    fit();
    return seq_;
}

std::vector<SvcEvent> SvcEvents::pending(const std::string& id) const
{
    std::vector<SvcEvent> out;
    for (const Rec& r : recs_)
        if (r.id == id)
            out.push_back(r.e);
    return out;
}

std::vector<std::string> SvcEvents::due(const std::string& id, uint32_t run, int64_t now) const
{
    std::vector<std::string> out;
    for (const Rec& r : recs_)
        if (r.id == id && r.e.stamped && r.hold == SvcPlayHold::None && r.due <= now && (!r.run || r.run != run))
            out.push_back(r.e.play);
    return out;
}

SvcEvents::Rec* SvcEvents::rec(const std::string& id, const std::string& play)
{
    for (Rec& r : recs_)
        if (r.id == id && r.e.play == play)
            return &r;
    return nullptr;
}

const SvcEvent* SvcEvents::find(const std::string& id, const std::string& play) const
{
    for (const Rec& r : recs_)
        if (r.id == id && r.e.play == play)
            return &r.e;
    return nullptr;
}

void SvcEvents::sent(const std::string& id, const std::string& play, uint32_t run, int64_t now, size_t frame)
{
    if (Rec* r = rec(id, play)) {
        r->run = run;
        r->sent_at = now;
        r->frame = frame;
    }
}

size_t SvcEvents::flight(const std::string& id, uint32_t run) const
{
    size_t n = 0;
    for (const Rec& r : recs_)
        if (r.id == id && run && r.run == run)
            n += r.frame;
    return n;
}

bool SvcEvents::answer(const std::string& id, const std::string& play, uint32_t run, uint8_t result,
                       uint32_t retry_ms, int64_t now)
{
    namespace pr = sp::val::PLAY_RESULT;
    Rec* r = rec(id, play);
    if (!r || !run || r->run != run || result > pr::offline)
        return false;
    r->run = 0;
    switch (result) {
    case pr::done:
        bytes_ -= r->bytes;
        recs_.erase(recs_.begin() + (r - recs_.data()));
        dirty_ = true;
        return true;
    case pr::refused:
        r->e.tries++;
        dirty_ = true;
        [[fallthrough]];
    case pr::kept:
        r->due = now + wait_ms(wait_ms_, r->waits, retry_ms);
        r->waits++;
        return true;
    case pr::parked:
        r->hold = SvcPlayHold::Parked;
        return true;
    default:
        r->hold = SvcPlayHold::Offline;
        return true;
    }
}

void SvcEvents::exited(const std::string& id, uint32_t run, bool counted)
{
    for (Rec& r : recs_) {
        if (r.id != id || !run || r.run != run)
            continue;
        r.run = 0;
        if (counted) {
            r.e.tries++;
            dirty_ = true;
        }
    }
}

size_t SvcEvents::release(const std::string& id, SvcPlayHold h)
{
    size_t n = 0;
    for (Rec& r : recs_)
        if (r.id == id && r.hold == h) {
            r.hold = SvcPlayHold::None;
            r.due = 0;
            n++;
        }
    return n;
}

size_t SvcEvents::stamp(uint64_t boot, int64_t offset_ms)
{
    size_t n = 0;
    for (Rec& r : recs_) {
        if (r.e.stamped || r.e.boot != boot)
            continue;
        svc_event_stamp(r.e, offset_ms);
        n++;
    }
    dirty_ = dirty_ || n;
    return n;
}

size_t SvcEvents::unstamped(const std::string& id) const
{
    size_t n = 0;
    for (const Rec& r : recs_)
        n += r.id == id && !r.e.stamped;
    return n;
}

std::map<std::string, SvcPlayDrops> SvcEvents::prune(int64_t unix_ms, bool clock, const std::set<std::string>& held)
{
    std::map<std::string, SvcPlayDrops> out;
    for (auto it = recs_.begin(); it != recs_.end();) {
        bool tries = it->e.tries >= kSvcPlayTries;
        bool old = !tries && clock && it->e.stamped && !held.count(it->id) && unix_ms - it->e.end_at > kSvcPlayAgeMs;
        if (!tries && !old) {
            ++it;
            continue;
        }
        SvcPlayDrops& d = out[it->id];
        (tries ? d.tries : d.old)++;
        bytes_ -= it->bytes;
        it = recs_.erase(it);
        dirty_ = true;
    }
    return out;
}

bool SvcEvents::waiting(const std::string& id, uint32_t run, int64_t now) const
{
    for (const Rec& r : recs_)
        if (r.id == id && run && r.run == run && now - r.sent_at < sent_ms_)
            return true;
    return false;
}

int64_t SvcEvents::next_at(const std::string& id, uint32_t run, int64_t now) const
{
    int64_t at = INT64_MAX;
    for (const Rec& r : recs_) {
        if (r.id != id)
            continue;
        if (run && r.run == run && r.sent_at + sent_ms_ > now)
            at = std::min(at, r.sent_at + sent_ms_);
        else if (r.e.stamped && r.hold == SvcPlayHold::None && (!r.run || r.run != run) && r.due > now)
            at = std::min(at, r.due);
    }
    return at;
}

void SvcEvents::drop(const std::string& id)
{
    size_t n = recs_.size();
    for (auto it = recs_.begin(); it != recs_.end();) {
        if (it->id == id) {
            bytes_ -= it->bytes;
            it = recs_.erase(it);
        } else {
            ++it;
        }
    }
    if (n != recs_.size())
        dirty_ = true;
}

size_t SvcEvents::count(const std::string& id) const
{
    size_t n = 0;
    for (const Rec& r : recs_)
        n += id == r.id;
    return n;
}

std::set<std::string> SvcEvents::ids() const
{
    std::set<std::string> out;
    for (const Rec& r : recs_)
        out.insert(r.id);
    return out;
}

}
