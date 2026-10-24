#include "events.h"

#include <algorithm>
#include <cstring>

#include "../lib/util.h"
#include "manifest.h"

namespace fd {

namespace {

constexpr char kMagic[4] = {'F', 'D', 'S', 'E'};
constexpr size_t kHead = 12;

void put(std::vector<uint8_t>& o, uint64_t v, int n)
{
    for (int i = 0; i < n; i++)
        o.push_back((uint8_t)(v >> (8 * i)));
}

uint64_t get(const uint8_t* p, int n)
{
    uint64_t v = 0;
    for (int i = n; i-- > 0;)
        v = v << 8 | p[i];
    return v;
}

}

bool SvcEvents::load(const std::string& path)
{
    path_ = path;
    recs_.clear();
    recs_.reserve(kMax);
    seq_ = 0;
    std::vector<uint8_t> b;
    if (!read_file(path, b, kSvcEventsRam + kHead) || b.size() < kHead || memcmp(b.data(), kMagic, 4) ||
        get(b.data() + 4, 4) != 1)
        return false;
    seq_ = (uint32_t)get(b.data() + 8, 4);
    size_t at = kHead;
    while (at < b.size()) {
        size_t n = b[at];
        if (at + 1 + n + 33 > b.size())
            return false;
        Rec r;
        std::string id((const char*)b.data() + at + 1, n);
        const uint8_t* p = b.data() + at + 1 + n;
        r.e.seq = (uint32_t)get(p, 4);
        r.e.key = get(p + 4, 8);
        r.e.kind = p[12];
        r.e.position_ms = (uint32_t)get(p + 13, 4);
        r.e.played_ms = (uint32_t)get(p + 17, 4);
        r.e.unix_s = (int64_t)get(p + 21, 8);
        uint32_t crc = (uint32_t)get(p + 29, 4);
        if (!svc_id_ok(id) || crc != crc32(b.data() + at, 1 + n + 29))
            return false;
        memcpy(r.id, id.data(), id.size());
        recs_.push_back(r);
        at += 1 + n + 33;
    }
    if (recs_.size() > kMax)
        recs_.erase(recs_.begin(), recs_.end() - (long)kMax);
    return true;
}

std::vector<uint8_t> SvcEvents::encode() const
{
    std::vector<uint8_t> o(kMagic, kMagic + 4);
    put(o, 1, 4);
    put(o, seq_, 4);
    for (const Rec& r : recs_) {
        size_t at = o.size(), n = strlen(r.id);
        o.push_back((uint8_t)n);
        o.insert(o.end(), r.id, r.id + n);
        put(o, r.e.seq, 4);
        put(o, r.e.key, 8);
        o.push_back(r.e.kind);
        put(o, r.e.position_ms, 4);
        put(o, r.e.played_ms, 4);
        put(o, (uint64_t)r.e.unix_s, 8);
        put(o, crc32(o.data() + at, o.size() - at), 4);
    }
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
    Rec r;
    memcpy(r.id, id.data(), std::min(id.size(), sizeof r.id - 1));
    r.e = e;
    if (recs_.size() >= kMax) {
        recs_.erase(recs_.begin());
        dropped_++;
    }
    recs_.reserve(kMax);
    recs_.push_back(r);
    dirty_ = true;
    return e.seq;
}

std::vector<SvcEvent> SvcEvents::pending(const std::string& id) const
{
    std::vector<SvcEvent> out;
    for (const Rec& r : recs_)
        if (id == r.id)
            out.push_back(r.e);
    return out;
}

bool SvcEvents::ack(const std::string& id, uint32_t upto)
{
    size_t n = recs_.size();
    for (auto it = recs_.begin(); it != recs_.end();)
        it = it->id == id && it->e.seq <= upto ? recs_.erase(it) : it + 1;
    dirty_ = dirty_ || n != recs_.size();
    return n != recs_.size();
}

void SvcEvents::drop(const std::string& id)
{
    size_t n = recs_.size();
    for (auto it = recs_.begin(); it != recs_.end();)
        it = it->id == id ? recs_.erase(it) : it + 1;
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
