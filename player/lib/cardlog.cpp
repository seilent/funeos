#include "cardlog.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>

#include "../core/ifaces.h"
#include "util.h"

namespace fd {

namespace {

constexpr int64_t kDayS = 86400;

template <class T> void put(std::vector<uint8_t>& out, const T& v)
{
    const uint8_t* p = (const uint8_t*)&v;
    out.insert(out.end(), p, p + sizeof v);
}

struct Cursor {
    const std::vector<uint8_t>& b;
    size_t at;
    bool ok = true;

    bool raw(void* p, size_t n)
    {
        ok = ok && b.size() - at >= n;
        if (ok) {
            memcpy(p, b.data() + at, n);
            at += n;
        }
        return ok;
    }
    template <class T> T get()
    {
        T v{};
        raw(&v, sizeof v);
        return v;
    }
    std::string str()
    {
        uint32_t len = get<uint32_t>();
        ok = ok && b.size() - at >= len;
        if (!ok)
            return {};
        std::string s((const char*)b.data() + at, len);
        at += len;
        return s;
    }
};

void put_key(std::vector<uint8_t>& out, const std::string& k)
{
    put(out, (uint32_t)k.size());
    out.insert(out.end(), k.begin(), k.end());
}

std::map<std::string, CardMark> marks_at(const std::vector<uint8_t>& b, size_t& at)
{
    std::map<std::string, CardMark> m;
    Cursor c{b, 0};
    uint32_t count = c.get<uint32_t>();
    for (uint32_t i = 0; c.ok && i < count; i++) {
        std::string key = c.str();
        CardMark k;
        k.size = c.get<uint64_t>();
        if (c.ok)
            m[key] = k;
    }
    at = c.ok ? c.at : 0;
    return c.ok ? m : std::map<std::string, CardMark>();
}

}

std::vector<uint8_t> card_marks_bytes(const std::map<std::string, CardMark>& m)
{
    std::vector<uint8_t> b;
    put(b, (uint32_t)m.size());
    for (const auto& kv : m) {
        put(b, (uint32_t)kv.first.size());
        b.insert(b.end(), kv.first.begin(), kv.first.end());
        put(b, kv.second.size);
    }
    return b;
}

std::map<std::string, CardMark> card_marks(const std::vector<uint8_t>& b)
{
    size_t at = 0;
    return marks_at(b, at);
}

CardLog::CardLog() : marks_(card_marks_bytes({})) {}

void CardLog::attach(Persist* p, const std::string& data_path) { store_.attach(p, data_path, "card log queue"); }

void CardLog::load()
{
    store_.load();
    const std::vector<uint8_t>& b = store_.meta();
    size_t at = 0;
    marks_at(b, at);
    marks_ = at ? std::vector<uint8_t>(b.begin(), b.begin() + (long)at) : card_marks_bytes({});
    if (!at && !b.empty())
        fprintf(stderr, "funeos: card log queue marks unreadable, saved as none\n");
    cards_.clear();
    fresh_ = b.size() - at < sizeof kCardLogSection ||
             memcmp(b.data() + at, kCardLogSection, sizeof kCardLogSection) != 0;
    if (fresh_)
        return;
    Cursor c{b, at + sizeof kCardLogSection};
    reader_s_ = c.get<int64_t>();
    comp_ = c.get<uint8_t>();
    std::deque<PlayEntry>& q = store_.edit();
    uint32_t keys = c.get<uint32_t>();
    for (uint32_t k = 0; c.ok && k < keys; k++) {
        std::string key = c.str();
        uint32_t n = c.get<uint32_t>();
        for (uint32_t i = 0; c.ok && i < n; i++) {
            uint32_t seq = c.get<uint32_t>();
            uint64_t off = c.get<uint64_t>();
            uint32_t len = c.get<uint32_t>();
            uint64_t hash = c.get<uint64_t>();
            uint8_t flags = c.get<uint8_t>();
            auto it = std::lower_bound(q.begin(), q.end(), seq, [](const PlayEntry& e, uint32_t s) { return e.seq < s; });
            if (!c.ok || it == q.end() || it->seq != seq || it->card != key)
                continue;
            it->placed = true;
            it->place_off = off;
            it->place_len = len;
            it->place_hash = hash;
            it->place_flags = flags;
        }
    }
    keys = c.get<uint32_t>();
    for (uint32_t k = 0; c.ok && k < keys; k++) {
        std::string key = c.str();
        uint32_t n = c.get<uint32_t>();
        for (uint32_t i = 0; c.ok && i < n; i++) {
            Range r;
            r.line.off = c.get<uint64_t>();
            r.line.len = c.get<uint32_t>();
            r.line.hash = c.get<uint64_t>();
            r.n = ++order_;
            if (c.ok)
                cards_[key].clear.push_back(r);
        }
    }
    done_.clear();
    if (c.ok && b.size() - c.at >= sizeof kCardLogDoneSection &&
        memcmp(b.data() + c.at, kCardLogDoneSection, sizeof kCardLogDoneSection) == 0) {
        c.at += sizeof kCardLogDoneSection;
        uint32_t logs = c.get<uint32_t>();
        for (uint32_t l = 0; c.ok && l < logs; l++) {
            DoneLog d;
            d.id = c.get<uint64_t>();
            d.key = c.str();
            d.lost = c.get<uint8_t>() != 0;
            uint32_t n = c.get<uint32_t>();
            for (uint32_t i = 0; c.ok && i < n; i++) {
                ScrobDoneItem it;
                it.seq = c.get<uint32_t>();
                it.start_s = c.get<int64_t>();
                it.artist = c.str();
                it.title = c.str();
                it.sent_to = c.get<uint8_t>();
                if (c.ok && d.items.size() < kScrobDone)
                    d.items.push_back(std::move(it));
            }
            if (c.ok && done_.size() < 2 * kScrobDoneLogs)
                done_.push_back(std::move(d));
        }
    }
    if (!c.ok)
        fprintf(stderr, "funeos: card log queue card record bad, read in part\n");
}

void CardLog::add(PlayEntry e) { store_.append(std::move(e)); }

uint64_t CardLog::sub_id(const std::string& key) const
{
    uint64_t id = store_.id();
    std::string s((const char*)&id, sizeof id);
    return hash64(s + key);
}

bool CardLog::sub_key(uint64_t id, const std::string& adopted, std::string& key) const
{
    std::set<std::string> keys = {adopted, kCardNone};
    for (const PlayEntry& e : store_.entries())
        keys.insert(e.card);
    for (const auto& kv : cards_)
        if (!kv.second.clear.empty())
            keys.insert(kv.first);
    for (const DoneLog& d : done_)
        if (!d.items.empty() || d.lost)
            keys.insert(d.key);
    for (const std::string& k : keys)
        if (sub_id(k) == id) {
            key = k;
            return true;
        }
    return false;
}

void CardLog::serve(const std::string& key, uint32_t after, const std::function<bool(const PlayEntry&)>& fn) const
{
    size_t served = store_.served_count(), i = 0;
    for (const PlayEntry& e : store_.entries()) {
        if (i++ >= served)
            break;
        if ((e.card.empty() && !key.empty()) || (!bound() && e.seq >= bind_from_))
            break;
        if (e.card != key)
            continue;
        if (!win_.empty() && e.card == win_key_ && std::find(win_.begin(), win_.end(), e.seq) != win_.end())
            break;
        if (e.seq > after && !fn(e))
            break;
    }
}

uint32_t CardLog::newest(const std::string& key) const
{
    uint32_t last = 0;
    serve(key, 0, [&last](const PlayEntry& e) {
        last = e.seq;
        return true;
    });
    return last;
}

uint32_t CardLog::held(const std::string& key) const
{
    for (const PlayEntry& e : store_.entries())
        if (e.card == key)
            return e.seq;
    return 0;
}

void CardLog::bind(const std::string& key)
{
    if (key.empty() || window_open())
        return;
    auto loose = [](const PlayEntry& e) { return e.card.empty(); };
    auto first = std::find_if(store_.entries().begin(), store_.entries().end(), loose);
    if (first == store_.entries().end())
        return;
    if (bound())
        bind_from_ = first->seq;
    for (PlayEntry& e : store_.edit())
        if (loose(e))
            e.card = key;
    bind_gen_ = store_.restamp();
}

void CardLog::clear_add(const std::string& key, const CardLine& l) { cards_[key].clear.push_back({l, ++order_}); }

void CardLog::trim_clears()
{
    size_t total = 0;
    for (const auto& kv : cards_)
        total += kv.second.clear.size();
    std::map<std::string, size_t> left;
    for (; total > kCardClearMax; total--) {
        Card* old = nullptr;
        const std::string* name = nullptr;
        for (auto& kv : cards_)
            if (!kv.second.clear.empty() && (!old || kv.second.clear.front().n < old->clear.front().n)) {
                old = &kv.second;
                name = &kv.first;
            }
        old->clear.erase(old->clear.begin());
        left[*name]++;
    }
    for (const auto& kv : left)
        fprintf(stderr, "funeos: card log: %zu sent lines left on card %s\n", kv.second, kv.first.c_str());
}

size_t CardLog::clear_count(const std::string& key) const
{
    auto it = cards_.find(key);
    return it == cards_.end() ? 0 : it->second.clear.size();
}

void CardLog::ack(const std::string& key, uint32_t up_to)
{
    std::vector<uint32_t> drop;
    bool moved = false;
    for (const PlayEntry& e : store_.entries()) {
        if (e.seq > up_to)
            break;
        if (e.card != key)
            continue;
        if (e.placed && !(e.place_flags & kPlaceLost)) {
            clear_add(key, {e.place_off, e.place_len, e.place_hash});
            moved = true;
        }
        drop.push_back(e.seq);
    }
    if (moved)
        trim_clears();
    if (drop.empty())
        return;
    store_.drop(drop);
    save();
}

void CardLog::window(const std::string& key, std::vector<uint32_t> seqs)
{
    win_key_ = key;
    win_ = std::move(seqs);
}

CardLog::DoneLog* CardLog::done_log(const std::string& key)
{
    uint64_t id = sub_id(key);
    for (DoneLog& d : done_)
        if (d.key == key && d.id == id)
            return &d;
    return nullptr;
}

void CardLog::lose(const std::string& key)
{
    if (DoneLog* d = done_log(key)) {
        d->lost = true;
        return;
    }
    DoneLog d;
    d.id = sub_id(key);
    d.key = key;
    d.lost = true;
    done_.push_back(std::move(d));
}

void CardLog::done_prune()
{
    std::set<std::string> gone;
    for (auto it = done_.begin(); it != done_.end();)
        if (it->id != sub_id(it->key)) {
            if (!it->items.empty() || it->lost)
                gone.insert(it->key);
            it = done_.erase(it);
        } else {
            ++it;
        }
    for (const std::string& k : gone)
        lose(k);
    size_t held = 0;
    for (const DoneLog& d : done_)
        held += !d.items.empty();
    for (DoneLog& d : done_) {
        if (held <= kScrobDoneLogs)
            break;
        if (d.items.empty())
            continue;
        d.items.clear();
        d.lost = true;
        held--;
    }
    for (auto it = done_.begin(); done_.size() > 2 * kScrobDoneLogs && it != done_.end();)
        it = it->items.empty() ? done_.erase(it) : it + 1;
}

void CardLog::done_add(const std::string& key, const std::vector<ScrobDoneItem>& items)
{
    if (items.empty())
        return;
    done_prune();
    DoneLog* d = done_log(key);
    if (!d) {
        DoneLog n;
        n.id = sub_id(key);
        n.key = key;
        done_.push_back(std::move(n));
        d = &done_.back();
    }
    for (const ScrobDoneItem& it : items)
        d->items.push_back(it);
    while (d->items.size() > kScrobDone) {
        d->items.pop_front();
        d->lost = true;
    }
    done_prune();
}

const std::deque<ScrobDoneItem>* CardLog::done(const std::string& key)
{
    done_prune();
    DoneLog* d = done_log(key);
    return d && !d->items.empty() ? &d->items : nullptr;
}

bool CardLog::done_lost(const std::string& key)
{
    done_prune();
    DoneLog* d = done_log(key);
    return d && d->lost;
}

void CardLog::done_ack(const std::string& key, uint32_t up_to, bool lost_said)
{
    DoneLog* d = done_log(key);
    if (!d)
        return;
    while (!d->items.empty() && d->items.front().seq <= up_to)
        d->items.pop_front();
    if (lost_said)
        d->lost = false;
    if (d->items.empty() && !d->lost)
        done_.erase(done_.begin() + (d - done_.data()));
    save();
}

void CardLog::done_wipe()
{
    bool any = false;
    for (DoneLog& d : done_)
        if (!d.items.empty()) {
            d.items.clear();
            d.lost = any = true;
        }
    if (any)
        save();
}

void CardLog::reader(int64_t wall, bool timed)
{
    if (!timed)
        return;
    fresh_ = false;
    if (reader_s_ > wall || wall - reader_s_ >= kDayS) {
        reader_s_ = wall;
        save();
    }
}

void CardLog::set_comp(uint8_t c)
{
    if (c == comp_)
        return;
    comp_ = c;
    save();
}

void CardLog::save()
{
    std::vector<uint8_t> b = marks_;
    if (!fresh_) {
        b.insert(b.end(), kCardLogSection, kCardLogSection + sizeof kCardLogSection);
        put(b, reader_s_);
        put(b, comp_);
        std::map<std::string, std::vector<const PlayEntry*>> by;
        for (const PlayEntry& e : store_.entries())
            if (e.placed)
                by[e.card].push_back(&e);
        put(b, (uint32_t)by.size());
        for (const auto& kv : by) {
            put_key(b, kv.first);
            put(b, (uint32_t)kv.second.size());
            for (const PlayEntry* e : kv.second) {
                put(b, e->seq);
                put(b, e->place_off);
                put(b, e->place_len);
                put(b, e->place_hash);
                put(b, e->place_flags);
            }
        }
        uint32_t keys = 0;
        for (const auto& kv : cards_)
            keys += !kv.second.clear.empty();
        put(b, keys);
        for (const auto& kv : cards_) {
            if (kv.second.clear.empty())
                continue;
            put_key(b, kv.first);
            put(b, (uint32_t)kv.second.clear.size());
            for (const Range& r : kv.second.clear) {
                put(b, r.line.off);
                put(b, r.line.len);
                put(b, r.line.hash);
            }
        }
        if (!done_.empty()) {
            b.insert(b.end(), kCardLogDoneSection, kCardLogDoneSection + sizeof kCardLogDoneSection);
            put(b, (uint32_t)done_.size());
            for (const DoneLog& d : done_) {
                put(b, d.id);
                put_key(b, d.key);
                put(b, (uint8_t)d.lost);
                put(b, (uint32_t)d.items.size());
                for (const ScrobDoneItem& it : d.items) {
                    put(b, it.seq);
                    put(b, it.start_s);
                    put_key(b, it.artist);
                    put_key(b, it.title);
                    put(b, it.sent_to);
                }
            }
        }
    }
    store_.set_meta(std::move(b));
}

void CardLog::mode(const CardState& st)
{
    if (!st.timed)
        return;
    if (fresh_) {
        fresh_ = false;
        if (st.phone)
            reader_s_ = st.wall;
        save();
    }
    if (reader_s_ > st.wall) {
        reader_s_ = st.wall;
        save();
    }
}

void CardLog::edge(const CardState& st)
{
    bool mounted = st.mounts != mounts_;
    mounts_ = st.mounts;
    const PlayEntry* front = nullptr;
    for (auto it = store_.entries().begin(); mounted && !front && it != store_.entries().end(); ++it)
        if (!it->placed)
            front = &*it;
    if (front) {
        const std::string& key = front->card;
        uint32_t& n = missed_[key];
        n = key.empty() || key == kCardNone || key == st.key ? 0 : n + 1;
        if (n >= kCardLogMissMounts && !told_.count(key)) {
            told_.insert(key);
            size_t waiting = (size_t)std::count_if(store_.entries().begin(), store_.entries().end(),
                                                   [&](const PlayEntry& e) { return !e.placed && e.card == key; });
            fprintf(stderr, "funeos: card log: %zu plays wait for card %s, not mounted in %u mounts\n", waiting,
                    key.c_str(), kCardLogMissMounts);
        }
    }
}

void CardLog::tick(int64_t now, const CardState& st)
{
    store_.tick(now);
    edge(st);
    mode(st);
    std::vector<uint32_t> stale;
    for (const PlayEntry& e : store_.entries())
        if (!e.timed && !e.this_boot)
            stale.push_back(e.seq);
    if (!stale.empty()) {
        fprintf(stderr, "funeos: card log: %zu plays with no clock from an earlier boot dropped\n", stale.size());
        store_.drop(stale);
    }
}

}
