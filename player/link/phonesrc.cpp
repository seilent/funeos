#include "phonesrc.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <sys/eventfd.h>
#include <unistd.h>

#include "../audio/src/engine.h"
#include "../core/log.h"
#include "../core/logevent.h"
#include "../lib/util.h"
#include "../ui/btstate.h"
#include "server.h"

namespace fd {

static_assert(kPhoneChunks == 0 || kPhoneChunks <= board::kStreamPoolChunks, "the phone ring fits the stream pool");
static_assert(kPhoneChunks == 0 || board::kStreamPoolChunks >= 64, "the stream pool holds a full svc set");
static_assert(kPhoneChunks == 0 || kPhoneChunks >= 54, "the phone ring holds the 54 chunk floor");
static_assert(kPhoneChunks == 0 || kPhoneChunks > board::kPhoneNextChunks + 1, "the phone ring holds a current segment");
static_assert(kPhoneChunkBytes <= fa::kPoolChunk, "four slots fit a pool chunk");

namespace {

bool container_of(const std::string& mime, fa::Container& c)
{
    static const std::pair<const char*, fa::Container> kMap[] = {
        {"audio/flac", fa::Container::Flac}, {"audio/mpeg", fa::Container::Mp3}, {"audio/mp4", fa::Container::Mp4},
        {"audio/ogg", fa::Container::Vorbis}, {"audio/opus", fa::Container::Opus}, {"audio/wav", fa::Container::Wav}};
    for (const auto& e : kMap)
        if (mime == e.first) {
            c = e.second;
            return true;
        }
    return false;
}

bool advertised(fa::Container c)
{
    for (const std::string& m : phone_mime()) {
        fa::Container a;
        if (container_of(m, a) && a == c)
            return true;
    }
    return false;
}

int64_t trim_to(int64_t lo, int64_t read_hi)
{
    int64_t over = read_hi - 2 * kPhoneChunkBytes - lo;
    return over < 0 ? lo : lo + (over / kPhoneChunkBytes + 1) * kPhoneChunkBytes;
}

}

PhoneMarks phone_marks(uint32_t cap_chunks, int64_t byte_rate, const PhoneMarks& want)
{
    int64_t rate = byte_rate > 0 ? byte_rate : kPhoneStartRate;
    int64_t full = cap_chunks > 1 ? (int64_t)(cap_chunks - 1) * kPhoneChunkBytes * 1000 / rate : 0;
    PhoneMarks m;
    m.hold_off = std::max<int64_t>(1, std::min(want.hold_off, full));
    m.refill_at = std::min(want.refill_at, full);
    m.hold_on = std::min(want.hold_on, m.hold_off / 2);
    return m;
}

std::vector<std::string> phone_mime()
{
    std::vector<std::string> out;
    for (const char* m : kPhoneMime)
        if (board::kPhoneWav || strcmp(m, "audio/wav") != 0)
            out.push_back(m);
    return out;
}

std::string phone_path(const std::string& address, uint64_t file)
{
    return "phone:" + address + "/" + std::to_string(file);
}

bool phone_parse(const std::string& path, std::string& address, uint64_t& file)
{
    if (path.compare(0, 6, "phone:") != 0)
        return false;
    size_t slash = path.find('/', 6);
    if (slash == std::string::npos || slash == 6 || slash + 1 >= path.size())
        return false;
    for (size_t i = slash + 1; i < path.size(); i++)
        if (!isdigit((unsigned char)path[i]))
            return false;
    address = path.substr(6, slash - 6);
    file = strtoull(path.c_str() + slash + 1, nullptr, 10);
    return true;
}

std::string phone_address(const std::string& device)
{
    if (device == kLinkDevDevice)
        return device;
    std::string a = bt_address(device), out;
    for (char ch : a)
        if (ch != ':')
            out.push_back((char)toupper((unsigned char)ch));
    return out;
}

int64_t PhoneSeg::byte_rate() const
{
    return item.duration_ms ? std::max<int64_t>(1, size * 1000 / item.duration_ms) : kPhoneStartRate;
}

int64_t PhoneSeg::slot_len(int64_t at) const { return std::max<int64_t>(0, std::min(kPhoneSlot, size - at)); }

int64_t PhoneSeg::side_hi() const
{
    if (!side)
        return side_lo;
    int64_t at = side_lo;
    for (int k = 0; k < kPhoneSideSlots; k++) {
        int64_t start = side_lo + k * kPhoneSlot;
        if (start >= side_top)
            break;
        int64_t len = std::min(kPhoneSlot, side_top - start);
        at = start + side_fill[k];
        if (side_fill[k] < len)
            break;
    }
    return at;
}

bool PhoneSeg::full_locked(uint32_t n) const { return hi >= size || hi - lo >= (int64_t)n * kPhoneChunkBytes; }

fa::Ready PhoneSeg::ready_locked(int64_t off, int64_t n) const
{
    if (failed || (closed && sources == 0))
        return fa::Ready::Failed;
    if (off >= size)
        return fa::Ready::End;
    int64_t end = off + std::max<int64_t>(1, std::min(n, size - off));
    if (off >= lo && off < hi)
        return hi >= std::min(end, lo + (int64_t)cap * kPhoneChunkBytes) ? fa::Ready::Yes : fa::Ready::Wait;
    int64_t sh = side_hi();
    if (side && off >= side_lo && off < sh)
        return sh >= std::min(end, side_top) ? fa::Ready::Yes : fa::Ready::Wait;
    return fa::Ready::Wait;
}

int64_t PhoneSeg::copy_locked(uint8_t* dst, int64_t n, int64_t off) const
{
    if (n <= 0 || failed || (closed && sources == 0))
        return 0;
    if (off >= lo && off < hi) {
        int64_t m = std::min(n, hi - off), done = 0;
        while (done < m) {
            int64_t at = off + done - lo;
            const Chunk& c = chunks[(size_t)(at / kPhoneChunkBytes)];
            int64_t in = at % kPhoneChunkBytes;
            int64_t take = std::min(m - done, kPhoneChunkBytes - in);
            memcpy(dst + done, c.p + in, (size_t)take);
            done += take;
        }
        return m;
    }
    int64_t sh = side_hi();
    if (side && off >= side_lo && off < sh) {
        int64_t m = std::min(n, sh - off);
        memcpy(dst, side_p + (off - side_lo), (size_t)m);
        return m;
    }
    return 0;
}

void PhoneSeg::wake_locked()
{
    for (Want& w : wants)
        if (w.waker && ready_locked(w.off, w.n) != fa::Ready::Wait) {
            fa::Waker* k = w.waker;
            w.waker = nullptr;
            w.ask = false;
            k->wake(fa::WakeData);
        }
}

void PhoneSeg::advance_locked()
{
    for (;;) {
        int64_t at = hi - lo;
        size_t idx = (size_t)(at / kPhoneChunkBytes);
        if (idx >= chunks.size() || hi >= size)
            return;
        int k = (int)(at % kPhoneChunkBytes / kPhoneSlot);
        int64_t start = lo + (int64_t)idx * kPhoneChunkBytes + k * kPhoneSlot;
        int64_t len = slot_len(start);
        hi = start + chunks[idx].fill[k];
        if (chunks[idx].fill[k] < len)
            return;
    }
}

PhoneHub::PhoneHub(fa::ChunkPool& pool, uint32_t next_cap, uint32_t current_cap, const PhoneMarks& marks)
    : pool_(pool), next_cap_(next_cap), current_cap_(current_cap), want_(marks),
      efd_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC))
{
}

PhoneHub::~PhoneHub()
{
    for (const std::shared_ptr<PhoneSeg>& s : segs_) {
        std::lock_guard<std::mutex> g(s->mu);
        free_chunks_locked(*s, 0);
        s->side = false;
        s->side_p = nullptr;
    }
    if (side_held_) {
        pool_.give(fa::ChunkOwner::Phone, side_p_);
        pool_.release(fa::ChunkOwner::Phone, 1);
    }
    if (efd_ >= 0)
        ::close(efd_);
}

void PhoneHub::poke()
{
    uint64_t one = 1;
    ssize_t w = write(efd_, &one, sizeof one);
    (void)w;
}

std::shared_ptr<PhoneSeg> PhoneHub::make_locked(const std::string& path, const PhoneItem& item,
                                                const std::string& address)
{
    auto s = std::make_shared<PhoneSeg>();
    s->id = ++next_id_ ? next_id_ : ++next_id_;
    s->path = path;
    s->address = address;
    s->item = item;
    s->size = (int64_t)item.size;
    s->cap = next_cap_;
    s->base = !base_flag_.empty() && access(base_flag_.c_str(), F_OK) == 0;
    segs_.push_back(s);
    return s;
}

std::shared_ptr<fa::StreamSource> PhoneHub::open(const std::string& path, fa::StreamSource* replaces)
{
    std::string address;
    uint64_t file = 0;
    if (!phone_parse(path, address, file))
        return nullptr;
    std::shared_ptr<fa::StreamSource> out;
    {
        std::lock_guard<std::mutex> g(mu_);
        std::shared_ptr<PhoneHub> self = shared_from_this();
        const LinkSource* was = dynamic_cast<const LinkSource*>(replaces);
        if (was && was->hub() == this && was->seg()->path == path) {
            std::lock_guard<std::mutex> sg(was->seg()->mu);
            if (!was->seg()->failed && !was->seg()->closed)
                out = std::make_shared<LinkSource>(self, was->seg(), true);
        }
        for (size_t i = 0; !out && i < segs_.size(); i++) {
            std::shared_ptr<PhoneSeg>& s = segs_[i];
            if (s->path != path)
                continue;
            std::lock_guard<std::mutex> sg(s->mu);
            if (!s->claimed && !s->failed && !s->closed)
                out = std::make_shared<LinkSource>(self, s, true);
        }
        if (!out) {
            const PhoneItem* it = item_locked(path);
            if (!it)
                return nullptr;
            std::shared_ptr<PhoneSeg> s = make_locked(path, *it, address);
            std::lock_guard<std::mutex> sg(s->mu);
            out = std::make_shared<LinkSource>(self, s, true);
        }
    }
    poke();
    return out;
}

std::shared_ptr<fa::StreamSource> PhoneHub::reader(const std::string& path)
{
    std::string address;
    uint64_t file = 0;
    if (!phone_parse(path, address, file))
        return nullptr;
    std::shared_ptr<fa::StreamSource> out;
    {
        std::lock_guard<std::mutex> g(mu_);
        std::shared_ptr<PhoneHub> self = shared_from_this();
        for (size_t i = segs_.size(); !out && i-- > 0;) {
            std::shared_ptr<PhoneSeg>& s = segs_[i];
            if (s->path != path)
                continue;
            std::lock_guard<std::mutex> sg(s->mu);
            if (!s->failed && !s->closed)
                out = std::make_shared<LinkSource>(self, s, false);
        }
        if (!out) {
            const PhoneItem* it = item_locked(path);
            if (!it)
                return nullptr;
            std::shared_ptr<PhoneSeg> s = make_locked(path, *it, address);
            std::lock_guard<std::mutex> sg(s->mu);
            out = std::make_shared<LinkSource>(self, s, false);
        }
    }
    poke();
    return out;
}

void PhoneHub::offer(const std::string& address, const std::vector<PhoneItem>& items)
{
    std::lock_guard<std::mutex> g(mu_);
    std::string prefix = phone_path(address, 0);
    prefix.pop_back();
    for (auto it = items_.begin(); it != items_.end();)
        it = it->first.compare(0, prefix.size(), prefix) ? std::next(it) : items_.erase(it);
    for (const PhoneItem& it : items)
        items_[phone_path(address, it.file)] = it;
}

const PhoneItem* PhoneHub::item_locked(const std::string& path) const
{
    auto it = items_.find(path);
    if (it != items_.end())
        return &it->second;
    auto q = queued_.find(path);
    return q == queued_.end() ? nullptr : &q->second;
}

void PhoneHub::queued(std::map<std::string, PhoneItem> items)
{
    std::lock_guard<std::mutex> g(mu_);
    queued_ = std::move(items);
}

void PhoneHub::keep(const std::vector<std::string>& paths)
{
    {
        std::lock_guard<std::mutex> g(mu_);
        for (const std::shared_ptr<PhoneSeg>& s : segs_) {
            if (std::find(paths.begin(), paths.end(), s->path) != paths.end())
                continue;
            std::lock_guard<std::mutex> sg(s->mu);
            if (s->claimed || s->sources > 0 || s->closed)
                continue;
            s->closed = true;
            stat_.reaped++;
        }
    }
    poke();
}

std::vector<std::shared_ptr<PhoneSeg>> PhoneHub::snapshot() const
{
    std::lock_guard<std::mutex> g(mu_);
    return segs_;
}

std::shared_ptr<PhoneSeg> PhoneHub::find(uint32_t id) const
{
    std::lock_guard<std::mutex> g(mu_);
    for (const std::shared_ptr<PhoneSeg>& s : segs_)
        if (s->id == id)
            return s;
    return nullptr;
}

size_t PhoneHub::items() const
{
    std::lock_guard<std::mutex> g(mu_);
    return items_.size();
}

size_t PhoneHub::segments() const
{
    std::lock_guard<std::mutex> g(mu_);
    return segs_.size();
}

std::vector<PhoneSegStat> PhoneHub::seg_stats() const
{
    std::vector<PhoneSegStat> out;
    for (const std::shared_ptr<PhoneSeg>& s : snapshot()) {
        std::lock_guard<std::mutex> g(s->mu);
        PhoneSegStat t;
        t.id = s->id;
        t.lo = s->lo;
        t.hi = s->hi;
        t.read_hi = s->read_hi;
        t.side = s->side;
        t.side_lo = s->side_lo;
        t.side_hi = s->side_hi();
        t.side_req = s->side_req;
        t.side_end = s->side_end;
        t.chunks = (uint32_t)s->chunks.size();
        t.cap = s->cap;
        t.refill_at = s->refill_at;
        t.gen = s->gen;
        t.sources = (uint32_t)s->sources;
        t.role = s->role;
        t.claimed = s->claimed;
        t.closed = s->closed;
        t.failed = s->failed;
        t.topped = s->topped;
        t.slow = s->slow < 2;
        t.code = s->code;
        out.push_back(t);
    }
    return out;
}

bool PhoneHub::lead(fa::StreamRole r) const
{
    return r == fa::StreamRole::Current || r == fa::StreamRole::FadeIn || r == fa::StreamRole::Fade;
}

void PhoneHub::free_chunks_locked(PhoneSeg& s, size_t from)
{
    while (s.chunks.size() > from) {
        pool_.give(fa::ChunkOwner::Phone, s.chunks.back().p);
        pool_.release(fa::ChunkOwner::Phone, 1);
        s.chunks.pop_back();
        stat_.freed++;
        stat_.free_tid = (long)self_tid();
    }
    if (s.chunks.empty())
        s.hi = s.read_hi = s.lo;
}

void PhoneHub::attach(const std::string& address, PhonePort* port, int64_t now)
{
    auto it = ports_.find(address);
    if (it != ports_.end() && it->second != port)
        detach(it->second, now);
    ports_[address] = port;
    port->pause(paused_, now);
    poke();
}

void PhoneHub::detach(PhonePort* port, int64_t now)
{
    (void)now;
    std::string address;
    for (auto it = ports_.begin(); it != ports_.end(); ++it)
        if (it->second == port) {
            address = it->first;
            ports_.erase(it);
            break;
        }
    issued_.erase(std::remove_if(issued_.begin(), issued_.end(), [&](const Issued& is) { return is.port == port; }),
                  issued_.end());
    if (address.empty())
        return;
    {
        std::lock_guard<std::mutex> g(mu_);
        std::string prefix = phone_path(address, 0);
        prefix.pop_back();
        for (auto it = items_.begin(); it != items_.end();) {
            bool used = false;
            for (const std::shared_ptr<PhoneSeg>& s : segs_)
                used |= s->path == it->first;
            it = it->first.compare(0, prefix.size(), prefix) || used ? std::next(it) : items_.erase(it);
        }
    }
    for (const std::shared_ptr<PhoneSeg>& s : snapshot()) {
        if (s->address != address)
            continue;
        std::lock_guard<std::mutex> g(s->mu);
        s->gen++;
        for (PhoneSeg::Chunk& c : s->chunks)
            std::fill(std::begin(c.open), std::end(c.open), false);
        std::fill(std::begin(s->side_open), std::end(s->side_open), false);
        s->slow_open = false;
        retry_.erase(std::remove_if(retry_.begin(), retry_.end(), [&](const Retry& r) { return r.seg == s->id; }),
                     retry_.end());
    }
}

void PhoneHub::set_paused(bool on, int64_t now)
{
    if (on == paused_)
        return;
    paused_ = on;
    for (auto& e : ports_)
        e.second->pause(on, now);
}

void PhoneHub::set_engine(const fa::Engine* e)
{
    long_ = [e] { return e && e->long_buffer(); };
}

void PhoneHub::set_screen_off(bool off)
{
    if (off == screen_off_)
        return;
    screen_off_ = off;
    poke();
}

int64_t PhoneHub::next_at() const
{
    int64_t t = -1;
    for (const Retry& r : retry_)
        if (!(r.busy && paused_) && (t < 0 || r.due < t))
            t = r.due;
    return t;
}

uint32_t PhoneHub::cap_of(const PhoneSeg& s, uint32_t tail) const
{
    switch (s.role) {
    case fa::StreamRole::Current:
        return current_cap_;
    case fa::StreamRole::FadeIn:
        return std::max(next_cap_, current_cap_ - std::min(current_cap_, tail));
    case fa::StreamRole::Fade:
        return (uint32_t)s.chunks.size();
    default:
        return next_cap_;
    }
}

PhoneMarks PhoneHub::want_of(const PhoneSeg& s, bool lng) const
{
    PhoneMarks w = want_;
    if (lng && !s.base && (int64_t)s.measured * 5 >= s.byte_rate() * 6)
        w.refill_at = kPhoneLongRefillMs;
    return w;
}

void PhoneHub::cancel_seg(uint32_t id, bool side, bool window, int64_t now)
{
    std::map<PhonePort*, std::vector<uint16_t>> seqs;
    for (Issued& is : issued_)
        if (is.seg == id && !is.cancelled && ((is.side && side) || (!is.side && window))) {
            is.cancelled = true;
            seqs[is.port].push_back(is.seq);
        }
    retry_.erase(std::remove_if(retry_.begin(), retry_.end(),
                                [&](const Retry& r) { return r.seg == id && ((r.side && side) || (!r.side && window)); }),
                 retry_.end());
    for (auto& e : seqs) {
        bool live = false;
        for (auto& p : ports_)
            live |= p.second == e.first;
        if (live)
            e.first->cancel(e.second, now);
        stat_.cancels++;
    }
}

void PhoneHub::fail(PhoneSeg& s, uint8_t code, int64_t now)
{
    (void)now;
    if (s.failed)
        return;
    s.failed = true;
    s.code = code;
    stat_.failed++;
    namespace e = proto::err;
    fprintf(stderr, "funeos: phone %s failed, error %u\n", bt_masked(s.path).c_str(), code);
    if (code == e::notFound)
        toast("phone file gone");
    else if (code == e::staleRev)
        toast("phone file changed");
    else if (code == e::refused)
        toast("phone app needs permission");
    s.wake_locked();
}

void PhoneHub::move_locked(PhoneSeg& s, int64_t to)
{
    int64_t base = to - to % kPhoneSlot;
    int64_t keep_from = std::max(s.lo, to - kPhoneKeepBehind);
    int64_t keep_lo = s.lo + (keep_from - s.lo) / kPhoneChunkBytes * kPhoneChunkBytes;
    bool keep = to >= s.lo && keep_from < s.hi && to < keep_lo + (int64_t)s.cap * kPhoneChunkBytes;
    for (PhoneSeg::Chunk& c : s.chunks)
        std::fill(std::begin(c.open), std::end(c.open), false);
    if (keep) {
        while (s.lo < keep_lo && !s.chunks.empty()) {
            pool_.give(fa::ChunkOwner::Phone, s.chunks.front().p);
            pool_.release(fa::ChunkOwner::Phone, 1);
            s.chunks.pop_front();
            s.lo += kPhoneChunkBytes;
            stat_.freed++;
            stat_.free_tid = (long)self_tid();
        }
    } else {
        free_chunks_locked(s, 0);
        s.lo = s.hi = base;
    }
    s.read_hi = std::max(s.read_hi, s.lo);
    if (!keep)
        s.read_hi = s.lo;
    s.gen++;
    s.slow = 0;
    s.slow_open = false;
    s.topped = false;
    s.side_req = s.side_end = -1;
    s.side_want = -1;
    s.away = -1;
    s.move_to = to;
    s.fills.clear();
    stat_.moves++;
}

void PhoneHub::trim_locked(PhoneSeg& s)
{
    while (s.chunks.size() > 1 && s.lo < trim_to(s.lo, s.read_hi) && s.lo + kPhoneChunkBytes <= s.hi) {
        pool_.give(fa::ChunkOwner::Phone, s.chunks.front().p);
        pool_.release(fa::ChunkOwner::Phone, 1);
        s.chunks.pop_front();
        s.lo += kPhoneChunkBytes;
        stat_.freed++;
        stat_.free_tid = (long)self_tid();
    }
}

void PhoneHub::asks(const std::shared_ptr<PhoneSeg>& sp, int64_t now)
{
    PhoneSeg& s = *sp;
    bool moved = false;
    {
        std::lock_guard<std::mutex> g(s.mu);
        if (s.failed || s.closed)
            return;
        s.wake_locked();
        for (PhoneSeg::Want& w : s.wants) {
            if (!w.ask || !w.waker)
                continue;
            int64_t off = w.off, n = std::max<int64_t>(1, std::min(w.n, s.size - w.off));
            if (s.ready_locked(off, 1) != fa::Ready::Wait)
                continue;
            int64_t sec = s.byte_rate();
            int64_t win_end = s.lo + (int64_t)s.cap * kPhoneChunkBytes;
            bool in_side = (s.side_req >= 0 && off >= s.side_req && off < s.side_end) ||
                           (s.side && off >= s.side_lo && off < s.side_top);
            bool next_to_side = s.side_req >= 0 && off >= s.side_end && off < s.side_end + kPhoneMissGap;
            if (w.claim && off >= s.lo && off < s.hi + sec && off < win_end) {
                s.away = -1;
                continue;
            }
            if (in_side) {
                if (!(s.side && off >= s.side_lo && off < s.side_top))
                    s.side_want = off;
                continue;
            }
            if (w.claim && (next_to_side || (off >= s.hi && off < s.hi + sec))) {
                move_locked(s, off);
                moved = true;
                continue;
            }
            s.side_req = off;
            s.side_end = off + n;
            s.side_want = off;
            if (w.claim)
                s.away = s.read_hi;
        }
    }
    if (moved)
        cancel_seg(s.id, false, true, now);
}

bool PhoneHub::side_take(const std::shared_ptr<PhoneSeg>& sp, int64_t now)
{
    PhoneSeg& s = *sp;
    bool me_lead;
    int64_t want;
    {
        std::lock_guard<std::mutex> g(s.mu);
        want = s.side_want;
        me_lead = lead(s.role) && s.claimed;
        if (want < 0)
            return s.side;
    }
    if (side_owner_ && side_owner_ != s.id) {
        std::shared_ptr<PhoneSeg> o = find(side_owner_);
        if (o) {
            bool o_lead, o_busy;
            {
                std::lock_guard<std::mutex> g(o->mu);
                o_lead = lead(o->role) && o->claimed;
                o_busy = !o->closed && !o->failed && o->side_hi() < o->side_top;
            }
            if (!(me_lead && !o_lead) && o_busy)
                return false;
            {
                std::lock_guard<std::mutex> g(o->mu);
                if (o_busy && o->side_req >= 0 && o->side_want < 0)
                    o->side_want = o->side_hi();
                o->side = false;
                o->side_p = nullptr;
            }
            cancel_seg(o->id, true, false, now);
            stat_.side_yields += o_busy;
        }
        side_owner_ = 0;
    } else if (side_owner_ == s.id) {
        cancel_seg(s.id, true, false, now);
    }
    if (!side_held_) {
        if (!pool_.reserve(fa::ChunkOwner::Phone, 1))
            return false;
        side_p_ = pool_.take(fa::ChunkOwner::Phone);
        if (!side_p_) {
            pool_.release(fa::ChunkOwner::Phone, 1);
            return false;
        }
        side_held_ = true;
    }
    bool mine = side_owner_ == s.id;
    side_owner_ = s.id;
    side_epoch_++;
    std::lock_guard<std::mutex> g(s.mu);
    int64_t old_lo = s.side_lo, old_hi = mine && s.side ? s.side_hi() : s.side_lo;
    int64_t end = std::min(s.side_end, s.size), lo = want;
    if (s.side_req >= 0 && want > s.side_req && end - want < kPhoneSideBytes)
        lo = std::max(s.side_req, end - kPhoneSideBytes);
    s.side = true;
    s.side_p = side_p_;
    s.side_lo = lo;
    s.side_top = std::min(lo + kPhoneSideBytes, s.size);
    std::fill(std::begin(s.side_fill), std::end(s.side_fill), 0);
    std::fill(std::begin(s.side_open), std::end(s.side_open), false);
    if (old_lo <= lo && old_hi > lo) {
        memmove(side_p_, side_p_ + (lo - old_lo), (size_t)(old_hi - lo));
        for (int k = 0; k < kPhoneSideSlots; k++) {
            int64_t start = lo + k * kPhoneSlot;
            if (start >= s.side_top)
                break;
            s.side_fill[k] = (uint16_t)std::clamp<int64_t>(old_hi - start, 0, std::min(kPhoneSlot, s.side_top - start));
        }
    }
    s.side_want = -1;
    stat_.sides++;
    return true;
}

bool PhoneHub::send(PhonePort& port, PhoneSeg& s, int64_t off, uint32_t len, bool side, int tries, int64_t now)
{
    uint16_t seq = port.read(s.item.file, s.item.rev, (uint64_t)off, len, now);
    if (!seq)
        return false;
    bool idle = std::none_of(issued_.begin(), issued_.end(), [&](const Issued& o) { return o.seg == s.id; });
    if (idle && (s.fills.empty() || now - s.fills.back().first >= kPhoneRateGapMs))
        s.fills.assign(1, {now, (int64_t)s.landed});
    Issued is;
    is.seq = seq;
    is.port = &port;
    is.seg = s.id;
    is.gen = s.gen;
    is.side_epoch = side ? side_epoch_ : 0;
    is.off = off;
    is.len = len;
    is.side = side;
    is.tries = tries;
    issued_.push_back(is);
    if (side) {
        s.side_open[(off - s.side_lo) / kPhoneSlot] = true;
        stat_.side_reads++;
    } else {
        int64_t at = off - s.lo;
        s.chunks[(size_t)(at / kPhoneChunkBytes)].open[at % kPhoneChunkBytes / kPhoneSlot] = true;
        if (s.slow < 2) {
            s.slow_open = true;
            stat_.slow_reads++;
        }
        stat_.reads++;
    }
    return true;
}

bool PhoneHub::issue_side(PhonePort& port, const std::shared_ptr<PhoneSeg>& sp, size_t window, int64_t now)
{
    PhoneSeg& s = *sp;
    std::lock_guard<std::mutex> g(s.mu);
    if (!s.side || s.failed || s.closed)
        return true;
    for (int k = 0; k < kPhoneSideSlots; k++) {
        int64_t start = s.side_lo + k * kPhoneSlot;
        if (start >= s.side_top)
            break;
        int64_t len = std::min(kPhoneSlot, s.side_top - start);
        if (s.side_fill[k] >= len || s.side_open[k])
            continue;
        if (port.reads_open() >= window ||
            !send(port, s, start + s.side_fill[k], (uint32_t)(len - s.side_fill[k]), true, 0, now))
            return false;
    }
    return true;
}

void PhoneHub::yield_main(PhonePort& port, const std::vector<uint32_t>& spare, int64_t now)
{
    std::vector<uint16_t> seqs;
    for (Issued& is : issued_) {
        if (is.port != &port || is.side || is.cancelled ||
            std::find(spare.begin(), spare.end(), is.seg) != spare.end())
            continue;
        is.cancelled = true;
        seqs.push_back(is.seq);
        std::shared_ptr<PhoneSeg> s = find(is.seg);
        if (!s)
            continue;
        std::lock_guard<std::mutex> g(s->mu);
        int64_t at = is.off - s->lo;
        if (is.gen != s->gen || at < 0 || (size_t)(at / kPhoneChunkBytes) >= s->chunks.size())
            continue;
        s->chunks[(size_t)(at / kPhoneChunkBytes)].open[at % kPhoneChunkBytes / kPhoneSlot] = false;
        if (s->slow < 2)
            s->slow_open = false;
    }
    if (seqs.empty())
        return;
    port.cancel(seqs, now);
    stat_.cancels++;
}

void PhoneHub::issue(PhonePort& port, const std::shared_ptr<PhoneSeg>& sp, int64_t now)
{
    PhoneSeg& s = *sp;
    std::lock_guard<std::mutex> g(s.mu);
    if (s.failed || s.closed || s.topped)
        return;
    for (int64_t start = s.hi - (s.hi - s.lo) % kPhoneSlot; start < s.size; start += kPhoneSlot) {
        if (port.reads_open() >= (size_t)kStreamWindow)
            return;
        int64_t at = start - s.lo;
        size_t idx = (size_t)(at / kPhoneChunkBytes);
        int k = (int)(at % kPhoneChunkBytes / kPhoneSlot);
        if (idx >= s.cap)
            return;
        if (idx >= s.chunks.size()) {
            if (!pool_.reserve(fa::ChunkOwner::Phone, 1))
                return;
            uint8_t* p = pool_.take(fa::ChunkOwner::Phone);
            if (!p) {
                pool_.release(fa::ChunkOwner::Phone, 1);
                return;
            }
            PhoneSeg::Chunk c;
            c.p = p;
            s.chunks.push_back(c);
        }
        PhoneSeg::Chunk& c = s.chunks[idx];
        int64_t len = s.slot_len(start);
        if (c.fill[k] >= len)
            continue;
        bool slow = s.slow < 2;
        if (slow && s.slow_open)
            return;
        if (c.open[k])
            continue;
        int64_t left = len - c.fill[k];
        int64_t lead_in = std::max<int64_t>(0, s.move_to - (start + c.fill[k]));
        uint32_t n = (uint32_t)(slow ? std::min<int64_t>(kPhoneSlowRead + lead_in, left) : left);
        if (!send(port, s, start + c.fill[k], n, false, 0, now) || slow)
            return;
    }
}

void PhoneHub::retries(PhonePort& port, const std::string& address, const std::vector<uint32_t>* hold, int64_t now)
{
    std::vector<Retry> due;
    for (size_t i = 0; i < retry_.size();) {
        Retry& r = retry_[i];
        bool held = hold && !r.side && std::find(hold->begin(), hold->end(), r.seg) == hold->end();
        if (held && r.due <= now && r.address == address)
            r.due = now + kPhoneBusyMs;
        if (r.due <= now && !(r.busy && paused_) && r.address == address && !held) {
            due.push_back(r);
            retry_.erase(retry_.begin() + (long)i);
        } else {
            i++;
        }
    }
    for (const Retry& r : due) {
        std::shared_ptr<PhoneSeg> s = find(r.seg);
        if (!s)
            continue;
        std::lock_guard<std::mutex> g(s->mu);
        if (s->failed || s->closed || r.gen != s->gen || (r.side && (!s->side || r.side_epoch != side_epoch_)))
            continue;
        if (r.side) {
            int k = (int)((r.off - s->side_lo) / kPhoneSlot);
            s->side_open[k] = false;
        } else {
            int64_t at = r.off - s->lo;
            if (at < 0 || (size_t)(at / kPhoneChunkBytes) >= s->chunks.size())
                continue;
            s->chunks[(size_t)(at / kPhoneChunkBytes)].open[at % kPhoneChunkBytes / kPhoneSlot] = false;
            if (s->slow < 2)
                s->slow_open = false;
        }
        stat_.retries++;
        if (port.reads_open() >= (size_t)kStreamWindow || !send(port, *s, r.off, r.len, r.side, r.tries, now)) {
            Retry again = r;
            again.due = now;
            retry_.push_back(again);
            if (r.side)
                s->side_open[(r.off - s->side_lo) / kPhoneSlot] = true;
            else
                s->chunks[(size_t)((r.off - s->lo) / kPhoneChunkBytes)].open[(r.off - s->lo) % kPhoneChunkBytes /
                                                                              kPhoneSlot] = true;
        }
    }
}

void PhoneHub::commit(PhoneSeg& s, const Issued& is, const LinkRead& r, int64_t now)
{
    namespace e = proto::err;
    if ((int64_t)r.size != s.size)
        return fail(s, e::staleRev, now);
    int64_t expect = std::min<int64_t>(is.len, s.size - is.off);
    int64_t got = (int64_t)r.data.size();
    if ((int64_t)r.offset != is.off || got > expect)
        return fail(s, e::badValue, now);
    if (is.side) {
        int k = (int)((is.off - s.side_lo) / kPhoneSlot);
        s.side_open[k] = false;
        if (is.off != s.side_lo + k * kPhoneSlot + s.side_fill[k]) {
            stat_.dropped++;
            return;
        }
        memcpy(s.side_p + (is.off - s.side_lo), r.data.data(), (size_t)got);
        s.side_fill[k] = (uint16_t)(s.side_fill[k] + got);
    } else {
        int64_t at = is.off - s.lo;
        if (at < 0 || (size_t)(at / kPhoneChunkBytes) >= s.chunks.size()) {
            stat_.dropped++;
            return;
        }
        PhoneSeg::Chunk& c = s.chunks[(size_t)(at / kPhoneChunkBytes)];
        int k = (int)(at % kPhoneChunkBytes / kPhoneSlot);
        int64_t start = is.off - (at % kPhoneSlot);
        c.open[k] = false;
        if (s.slow < 2)
            s.slow_open = false;
        if (is.off != start + c.fill[k]) {
            stat_.dropped++;
            return;
        }
        memcpy(c.p + at % kPhoneChunkBytes, r.data.data(), (size_t)got);
        c.fill[k] = (uint16_t)(c.fill[k] + got);
        if (s.slow < 2 && got == (int64_t)is.len)
            s.slow++;
        stat_.refetched += (uint64_t)std::max<int64_t>(0, std::min(s.max_hi, is.off + got) - is.off);
        s.advance_locked();
        s.max_hi = std::max(s.max_hi, s.hi);
        if (s.fills.size() < 2 || now - s.fills.back().first >= 100)
            s.fills.push_back({now, (int64_t)s.landed + got});
        else
            s.fills.back().second = (int64_t)s.landed + got;
        while (s.fills.size() > 2 && now - s.fills[1].first >= kPhoneRateMs)
            s.fills.pop_front();
        int64_t span = now - s.fills.front().first;
        if (span >= 1000)
            s.measured = (uint32_t)std::min<int64_t>(UINT32_MAX, ((int64_t)s.landed + got - s.fills.front().second) * 1000 / span);
        if (s.full_locked(s.cap))
            s.topped = true;
    }
    if (got == 0 && expect > 0) {
        Retry rt;
        rt.address = s.address;
        rt.seg = s.id;
        rt.gen = s.gen;
        rt.side_epoch = is.side_epoch;
        rt.off = is.off;
        rt.len = is.len;
        rt.side = is.side;
        rt.busy = true;
        rt.due = now + kPhoneBusyMs;
        if (is.side)
            s.side_open[(is.off - s.side_lo) / kPhoneSlot] = true;
        else
            s.chunks[(size_t)((is.off - s.lo) / kPhoneChunkBytes)].open[(is.off - s.lo) % kPhoneChunkBytes / kPhoneSlot] =
                true;
        retry_.push_back(rt);
    }
    s.landed += (uint64_t)got;
    stat_.landed += (uint64_t)got;
}

bool PhoneHub::reply(PhonePort* port, const LinkRead& r, int64_t now)
{
    auto it = std::find_if(issued_.begin(), issued_.end(),
                           [&](const Issued& is) { return is.port == port && is.seq == r.seq; });
    if (it == issued_.end())
        return false;
    Issued is = *it;
    issued_.erase(it);
    if (is.cancelled || r.cancelled) {
        stat_.dropped++;
        return true;
    }
    std::shared_ptr<PhoneSeg> sp = find(is.seg);
    if (!sp)
        return true;
    PhoneSeg& s = *sp;
    bool close = false;
    {
        std::lock_guard<std::mutex> g(s.mu);
        bool stale = is.side ? !s.side || is.side_epoch != side_epoch_ : is.gen != s.gen;
        if (stale || s.failed || s.closed) {
            stat_.dropped++;
            return true;
        }
        auto reopen = [&](bool busy, int tries, int64_t due) {
            Retry rt;
            rt.address = s.address;
            rt.seg = s.id;
            rt.gen = s.gen;
            rt.side_epoch = is.side_epoch;
            rt.off = is.off;
            rt.len = is.len;
            rt.side = is.side;
            rt.busy = busy;
            rt.tries = tries;
            rt.due = due;
            retry_.push_back(rt);
        };
        auto unopen = [&] {
            if (is.side) {
                s.side_open[(is.off - s.side_lo) / kPhoneSlot] = false;
            } else {
                int64_t at = is.off - s.lo;
                if (at >= 0 && (size_t)(at / kPhoneChunkBytes) < s.chunks.size())
                    s.chunks[(size_t)(at / kPhoneChunkBytes)].open[at % kPhoneChunkBytes / kPhoneSlot] = false;
                if (s.slow < 2)
                    s.slow_open = false;
            }
        };
        namespace e = proto::err;
        if (r.kind == LinkRead::Reply) {
            commit(s, is, r, now);
        } else if (r.kind == LinkRead::Error && r.code == e::busy) {
            reopen(true, is.tries, now + kPhoneBusyMs);
        } else if (r.kind == LinkRead::Error && r.code == e::cancelled) {
            unopen();
        } else if (r.kind == LinkRead::Error) {
            fail(s, r.code == e::notFound || r.code == e::staleRev || r.code == e::refused ? r.code : e::badValue,
                 now);
        } else if (r.kind == LinkRead::Timeout) {
            stat_.timeouts++;
            if (is.tries >= kPhoneTries)
                close = true;
            else
                reopen(false, is.tries + 1, now);
        } else {
            unopen();
        }
        s.wake_locked();
    }
    if (close) {
        fprintf(stderr, "funeos: phone %s read timed out %d times\n", bt_masked(s.path).c_str(), kPhoneTries + 1);
        stat_.closes++;
        port->close("stream timeout");
    }
    return true;
}

void PhoneHub::close_seg(const std::shared_ptr<PhoneSeg>& sp, int64_t now)
{
    cancel_seg(sp->id, true, true, now);
    {
        std::lock_guard<std::mutex> g(sp->mu);
        free_chunks_locked(*sp, 0);
        sp->side = false;
        sp->side_p = nullptr;
        sp->wake_locked();
    }
    if (side_owner_ == sp->id)
        side_owner_ = 0;
    retry_.erase(std::remove_if(retry_.begin(), retry_.end(), [&](const Retry& r) { return r.seg == sp->id; }),
                 retry_.end());
    std::lock_guard<std::mutex> g(mu_);
    segs_.erase(std::remove(segs_.begin(), segs_.end(), sp), segs_.end());
}

void PhoneHub::tick(int64_t now)
{
    uint64_t x;
    while (read(efd_, &x, sizeof x) > 0) {
    }
    std::vector<std::shared_ptr<PhoneSeg>> segs = snapshot();
    uint32_t tail = 0;
    bool tail_phone = false, fading = false;
    for (const std::shared_ptr<PhoneSeg>& s : segs) {
        bool gone, failed, told;
        {
            std::lock_guard<std::mutex> g(s->mu);
            gone = s->closed && s->sources == 0;
            failed = s->failed && !s->freed;
            told = s->format_bad && !s->told;
            if (told)
                s->told = true;
            if (s->role == fa::StreamRole::Fade && !gone) {
                tail += (uint32_t)s->chunks.size();
                tail_phone = true;
            }
            fading |= s->role == fa::StreamRole::FadeIn;
        }
        if (told)
            toast("phone format not supported");
        if (gone) {
            close_seg(s, now);
        } else if (failed) {
            cancel_seg(s->id, true, true, now);
            std::lock_guard<std::mutex> g(s->mu);
            free_chunks_locked(*s, 0);
            s->freed = true;
            if (side_owner_ == s->id) {
                s->side = false;
                s->side_p = nullptr;
                side_owner_ = 0;
            }
        }
    }
    if (fading && !tail_phone)
        tail = pool_.mapped(fa::ChunkOwner::Svc);
    bool lng = screen_off_ && long_ && long_();
    segs = snapshot();
    for (const std::shared_ptr<PhoneSeg>& s : segs) {
        {
            std::lock_guard<std::mutex> g(s->mu);
            if (s->failed || s->closed)
                continue;
            s->cap = cap_of(*s, tail);
            trim_locked(*s);
            PhoneMarks m = phone_marks(s->cap, s->byte_rate(), want_of(*s, lng));
            s->refill_at = m.refill_at;
            if (s->topped) {
                int64_t ahead = (s->hi - std::max(s->read_hi, s->lo)) * 1000 / s->byte_rate();
                if (ahead <= m.refill_at && !(s->hi >= s->size)) {
                    s->topped = false;
                    s->fills.clear();
                    log_info("funeos: phone refill %u at %lld ms ahead, mark %lld\n", s->id, (long long)ahead,
                             (long long)m.refill_at);
                }
            }
        }
        asks(s, now);
    }
    for (auto& e : ports_) {
        PhonePort& port = *e.second;
        if (port.held())
            continue;
        std::vector<std::shared_ptr<PhoneSeg>> order;
        for (int pass = 0; pass < 2; pass++)
            for (const std::shared_ptr<PhoneSeg>& s : segs) {
                if (s->address != e.first)
                    continue;
                bool l;
                {
                    std::lock_guard<std::mutex> g(s->mu);
                    l = lead(s->role) && s->claimed;
                }
                if (l == (pass == 0))
                    order.push_back(s);
            }
        bool seeking = false;
        std::vector<uint32_t> spare;
        for (const std::shared_ptr<PhoneSeg>& s : order) {
            std::lock_guard<std::mutex> g(s->mu);
            bool side_busy = s->side_req >= 0 && s->side && s->side_hi() < s->side_top;
            bool waits = lead(s->role) && s->claimed && !s->failed && !s->closed &&
                         ((s->side_want >= 0 && side_held_) || side_busy || (s->away >= 0 && s->read_hi == s->away));
            seeking |= waits;
            if (s->role == fa::StreamRole::FadeIn && !waits)
                spare.push_back(s->id);
        }
        retries(port, e.first, seeking ? &spare : nullptr, now);
        if (seeking)
            yield_main(port, spare, now);
        size_t window = (size_t)kStreamWindow + (seeking ? (size_t)kPhoneSideSlots : 0);
        for (const std::shared_ptr<PhoneSeg>& s : order) {
            if (port.reads_open() >= window)
                break;
            side_take(s, now);
            if (!issue_side(port, s, window, now))
                break;
            if (!seeking || std::find(spare.begin(), spare.end(), s->id) != spare.end())
                issue(port, s, now);
        }
    }
    if (side_held_ && !side_owner_ && segments() == 0) {
        pool_.give(fa::ChunkOwner::Phone, side_p_);
        pool_.release(fa::ChunkOwner::Phone, 1);
        side_p_ = nullptr;
        side_held_ = false;
    }
    holds();
    uint32_t peak = pool_.locked_peak();
    if (peak > locked_told_) {
        locked_told_ = peak;
        log_info("funeos: stream pool %u chunks locked\n", pool_.locked());
    }
}

std::shared_ptr<PhoneHub> phone_hub_start(fa::ChunkPool& pool)
{
    if constexpr (kPhoneChunks == 0) {
        (void)pool;
        return nullptr;
    } else {
        auto h = std::make_shared<PhoneHub>(pool, kPhoneNextCap, kPhoneCurrentCap);
        std::weak_ptr<PhoneHub> wh = h;
        fa::register_stream("phone:", [wh](const std::string& path, fa::StreamSource* replaces) -> std::shared_ptr<fa::StreamSource> {
            std::shared_ptr<PhoneHub> k = wh.lock();
            return k ? k->open(path, replaces) : nullptr;
        });
        return h;
    }
}

void phone_hub_stop() { fa::unregister_stream("phone:"); }

void PhoneHub::holds()
{
    std::shared_ptr<PhoneSeg> cur;
    for (const std::shared_ptr<PhoneSeg>& s : snapshot()) {
        std::lock_guard<std::mutex> g(s->mu);
        if (s->failed || s->closed || !s->claimed)
            continue;
        if (s->role == fa::StreamRole::FadeIn || (s->role == fa::StreamRole::Current && !cur))
            cur = s;
    }
    bool on = img_hold_;
    cur_id_ = 0;
    cur_ahead_ms_ = 0;
    cur_done_ = false;
    cur_address_.clear();
    cur_art_.clear();
    if (cur) {
        std::lock_guard<std::mutex> g(cur->mu);
        PhoneMarks m = phone_marks(cur->cap, cur->byte_rate(), want_);
        bool end = cur->hi >= cur->size;
        int64_t ahead = (cur->hi - std::max(cur->read_hi, cur->lo)) * 1000 / cur->byte_rate();
        if (!img_hold_ && !end && ahead < m.hold_on)
            on = true;
        else if (img_hold_ && (end || ahead >= m.hold_off))
            on = false;
        cur_id_ = cur->id;
        cur_ahead_ms_ = (uint32_t)std::clamp<int64_t>(ahead, 0, UINT32_MAX);
        cur_done_ = end || cur->topped || ahead >= m.hold_off;
        cur_address_ = cur->address;
        cur_art_ = cur->item.art;
    } else {
        on = false;
    }
    if (on != img_hold_) {
        img_hold_ = on;
        img_flips_++;
        log_event("funeos: phone imgHold %s\n", on ? "on" : "off");
    }
}

bool PhoneHub::art_ready(std::string& address, std::string& art) const
{
    if (!cur_id_ || img_hold_ || !cur_done_ || cur_art_.empty())
        return false;
    address = cur_address_;
    art = cur_art_;
    return true;
}

LinkSource::LinkSource(std::shared_ptr<PhoneHub> hub, std::shared_ptr<PhoneSeg> seg, bool claim)
    : hub_(std::move(hub)), seg_(std::move(seg)), claim_(claim)
{
    if (claim_) {
        seg_->sources++;
        seg_->claimed = true;
    }
    PhoneSeg::Want w;
    w.src = this;
    w.claim = claim_;
    seg_->wants.push_back(w);
}

LinkSource::~LinkSource()
{
    {
        std::lock_guard<std::mutex> g(seg_->mu);
        auto& v = seg_->wants;
        v.erase(std::remove_if(v.begin(), v.end(), [&](const PhoneSeg::Want& w) { return w.src == this; }), v.end());
        if (claim_ && --seg_->sources == 0)
            seg_->closed = true;
    }
    hub_->poke();
}

fa::Ready LinkSource::ready_at(int64_t off, int64_t n)
{
    std::lock_guard<std::mutex> g(seg_->mu);
    return seg_->ready_locked(off, n);
}

int64_t LinkSource::copy_at(void* dst, int64_t n, int64_t off)
{
    bool poke = false;
    int64_t m;
    {
        std::lock_guard<std::mutex> g(seg_->mu);
        PhoneSeg& s = *seg_;
        m = s.copy_locked(static_cast<uint8_t*>(dst), n, off);
        if (claim_ && m > 0 && off >= s.lo && off < s.hi) {
            int64_t before = (s.read_hi - s.lo) / kPhoneChunkBytes;
            s.read_hi = std::max(s.read_hi, off + m);
            poke = (s.read_hi - s.lo) / kPhoneChunkBytes != before;
        }
    }
    if (poke)
        hub_->poke();
    return m;
}

void LinkSource::want_at(int64_t off, int64_t n, fa::Waker* w)
{
    bool post = false;
    {
        std::lock_guard<std::mutex> g(seg_->mu);
        PhoneSeg& s = *seg_;
        for (PhoneSeg::Want& x : s.wants) {
            if (x.src != this)
                continue;
            x.waker = w;
            x.off = off;
            x.n = n;
            x.ask = false;
            if (!w)
                break;
            if (s.ready_locked(off, n) != fa::Ready::Wait) {
                x.waker = nullptr;
                w->wake(fa::WakeData);
            } else {
                x.ask = post = true;
            }
            break;
        }
    }
    if (post)
        hub_->poke();
}

uint64_t LinkSource::ahead() const
{
    std::lock_guard<std::mutex> g(seg_->mu);
    const PhoneSeg& s = *seg_;
    if (pos_ >= s.lo && pos_ < s.hi)
        return (uint64_t)(s.hi - pos_);
    int64_t sh = s.side_hi();
    return s.side && pos_ >= s.side_lo && pos_ < sh ? (uint64_t)(sh - pos_) : 0;
}

bool LinkSource::full() const
{
    std::lock_guard<std::mutex> g(seg_->mu);
    const PhoneSeg& s = *seg_;
    if (!(pos_ >= s.lo && pos_ < s.hi) && s.side && pos_ >= s.side_lo && pos_ < s.side_top)
        return s.side_hi() >= s.side_top;
    return s.full_locked(s.cap);
}

uint32_t LinkSource::rate() const
{
    std::lock_guard<std::mutex> g(seg_->mu);
    return seg_->measured;
}

void LinkSource::set_role(fa::StreamRole r)
{
    if (!claim_)
        return;
    {
        std::lock_guard<std::mutex> g(seg_->mu);
        seg_->role = r;
    }
    hub_->poke();
}

bool LinkSource::container_ok(fa::Container c) const
{
    if (advertised(c))
        return true;
    refuse();
    return false;
}

bool LinkSource::format_ok(const fa::PcmFormat& f, fa::Container c) const
{
    bool depth = c == fa::Container::Flac || c == fa::Container::Wav || c == fa::Container::Mp4;
    if (f.rate <= kPhoneMaxRate && (!depth || f.bits <= kPhoneMaxBits))
        return true;
    refuse();
    return false;
}

std::shared_ptr<fa::StreamSource> LinkSource::side_reader()
{
    std::lock_guard<std::mutex> g(seg_->mu);
    return std::make_shared<LinkSource>(hub_, seg_, false);
}

void LinkSource::refuse() const
{
    {
        std::lock_guard<std::mutex> g(seg_->mu);
        seg_->format_bad = true;
        seg_->failed = true;
    }
    hub_->poke();
}

bool LinkSource::failed() const
{
    std::lock_guard<std::mutex> g(seg_->mu);
    return seg_->failed;
}

bool LinkSource::window_readable(uint64_t& lo, uint64_t at, uint64_t& hi) const
{
    std::lock_guard<std::mutex> g(seg_->mu);
    const PhoneSeg& s = *seg_;
    int64_t a = (int64_t)lo, b = (int64_t)hi, t = (int64_t)at;
    if (s.failed || (s.closed && s.sources == 0))
        return false;
    if (!(t >= s.lo && t < s.hi) && s.side && t >= s.side_lo && t < s.side_top) {
        a = std::max(a, s.side_lo);
        b = std::min(b, s.side_top);
        lo = (uint64_t)a;
        hi = (uint64_t)b;
        return b <= s.side_hi() || waiter();
    }
    if (t >= s.lo)
        b = std::min(b, s.lo + ((t - s.lo) / kPhoneChunkBytes + 2) * kPhoneChunkBytes - 1);
    a = std::max(a, trim_to(s.lo, std::max(s.read_hi, b)));
    if (!claim_ || a >= s.hi || a > t)
        return false;
    lo = (uint64_t)a;
    hi = (uint64_t)b;
    return b <= s.hi || waiter();
}

PhoneSegStat LinkSource::seg_stat() const
{
    for (const PhoneSegStat& t : hub_->seg_stats())
        if (t.id == seg_->id)
            return t;
    PhoneSegStat t;
    t.id = seg_->id;
    t.closed = true;
    return t;
}

}
