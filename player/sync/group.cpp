#include "group.h"

#include <algorithm>
#include <cerrno>
#include <functional>
#include <tuple>

#include "../core/ifaces.h"
#include "bytes.h"
#include "table.h"

namespace fd {

namespace {

constexpr uint8_t kKnewMax = (uint8_t)SyncKnew::Other;

size_t lifted_count(const SyncSet& s)
{
    return (size_t)std::count_if(s.outs.begin(), s.outs.end(), [](const SyncOut& o) { return o.lifted; });
}

void put_set(SyncPack& o, const SyncSet& s)
{
    for (uint64_t v : {s.stamp, s.unit, s.card, s.area})
        o.u64(v);
    o.u8(s.removes);
    o.u8((uint8_t)s.since.size());
    for (const SyncSince& x : s.since) {
        o.u64(x.storage);
        o.u64(x.stamp);
    }
    o.u8((uint8_t)s.lines.size());
    for (const SyncLine& x : s.lines) {
        o.u64(x.from);
        o.u8((uint8_t)x.knew);
    }
    o.u8((uint8_t)s.outs.size());
    for (const SyncOut& x : s.outs) {
        o.str(x.what);
        o.u64(x.lifted);
    }
}

bool take_set(SyncUnpack& r, SyncSet& s)
{
    size_t from = r.at;
    for (uint64_t* v : {&s.stamp, &s.unit, &s.card, &s.area})
        *v = r.u64();
    s.removes = r.u8();
    size_t n = r.u8();
    r.ok = r.ok && n <= kSyncSinceMax;
    for (size_t i = 0; r.ok && i < n; i++) {
        SyncSince x;
        x.storage = r.u64();
        x.stamp = r.u64();
        for (const SyncSince& y : s.since)
            r.ok = r.ok && y.storage != x.storage;
        s.since.push_back(x);
    }
    n = r.u8();
    r.ok = r.ok && n <= kSyncModeLines;
    for (size_t i = 0; r.ok && i < n; i++) {
        SyncLine x;
        x.from = r.u64();
        uint8_t k = r.u8();
        r.ok = r.ok && k <= kKnewMax && (s.lines.empty() || s.lines.back().from < x.from);
        x.knew = (SyncKnew)k;
        s.lines.push_back(x);
    }
    n = r.u8();
    r.ok = r.ok && n <= 2 * kSyncOuts;
    for (size_t i = 0; r.ok && i < n; i++) {
        SyncOut x;
        x.what = r.str(kSyncOutMax);
        x.lifted = r.u64();
        r.ok = r.ok && !x.what.empty();
        for (const SyncOut& y : s.outs)
            r.ok = r.ok && y.what != x.what;
        s.outs.push_back(std::move(x));
    }
    size_t lifted = r.ok ? lifted_count(s) : 0;
    r.ok = r.ok && s.stamp && lifted <= kSyncOuts && s.outs.size() - lifted <= kSyncOuts && r.at - from <= kSyncSetMax;
    return r.ok;
}

uint64_t top_of(const SyncSet& s)
{
    uint64_t v = s.stamp;
    for (const SyncSince& x : s.since)
        v = std::max(v, x.stamp);
    for (const SyncLine& x : s.lines)
        v = std::max(v, x.from);
    for (const SyncOut& x : s.outs)
        v = std::max(v, x.lifted);
    return v;
}

uint64_t top_of(const SyncMember& m) { return std::max(m.admitted, m.named); }

template <class V> auto at_key(V& v, const WebKey& key) -> decltype(&v[0])
{
    for (auto& x : v)
        if (x.key == key)
            return &x;
    return nullptr;
}

bool same_word(const std::string& a, const std::string& b)
{
    if (a == b)
        return true;
    size_t at = a.find(':');
    bool path = a.compare(0, 4, "dir:") == 0 || a.compare(0, 5, "list:") == 0;
    return path && b.compare(0, at + 1, a, 0, at + 1) == 0 && sync_twin(a.substr(at + 1)) == sync_twin(b.substr(at + 1));
}

std::string trimmed(std::string what)
{
    while (what.compare(0, 4, "dir:") == 0 && what.size() > 4 && what.back() == '/')
        what.pop_back();
    return what;
}

}

uint64_t SyncSet::since_of(uint64_t storage) const
{
    for (const SyncSince& s : since)
        if (s.storage == storage)
            return s.stamp;
    return 0;
}

uint64_t SyncSet::newest_since() const
{
    uint64_t v = 0;
    for (const SyncSince& s : since)
        if (s.storage)
            v = std::max(v, s.stamp);
    return v;
}

SyncKnew SyncSet::knew(uint64_t at) const
{
    SyncKnew k = SyncKnew::None;
    for (const SyncLine& l : lines)
        if (l.from <= at)
            k = l.knew;
    return k;
}

bool SyncSet::join(uint64_t storage, uint64_t at)
{
    size_t cards = 0;
    for (const SyncSince& s : since) {
        if (s.storage == storage)
            return true;
        cards += s.storage && s.storage != area;
    }
    if (since.size() >= kSyncSinceMax || (storage && storage != area && cards >= kSyncCards))
        return false;
    since.push_back({storage, at});
    return true;
}

void SyncSet::leave(uint64_t storage)
{
    since.erase(std::remove_if(since.begin(), since.end(), [&](const SyncSince& s) { return s.storage == storage; }),
                since.end());
}

void SyncSet::note(SyncKnew k, uint64_t at)
{
    if (!lines.empty() && (lines.back().knew == k || lines.back().from >= at))
        return;
    lines.push_back({at, k});
    if (lines.size() > kSyncModeLines)
        lines.erase(lines.begin());
}

bool SyncSet::exclude(const std::string& word)
{
    std::string what = trimmed(word);
    if (what.empty() || what.size() > kSyncOutMax)
        return false;
    SyncSet was = *this;
    auto it = std::find_if(outs.begin(), outs.end(), [&](const SyncOut& o) { return same_word(o.what, what); });
    if (it == outs.end())
        outs.push_back({what, 0});
    else
        it->lifted = 0;
    size_t bytes = 0;
    for (const SyncOut& o : outs)
        bytes += 2 + o.what.size() + 8;
    if (outs.size() - lifted_count(*this) <= kSyncOuts && bytes <= kSyncSetOuts)
        return true;
    *this = std::move(was);
    return false;
}

bool SyncSet::lift(const std::string& word, uint64_t at)
{
    std::string what = trimmed(word);
    auto it = std::find_if(outs.begin(), outs.end(), [&](const SyncOut& o) { return same_word(o.what, what); });
    if (it == outs.end())
        return false;
    if (it->lifted)
        return true;
    if (lifted_count(*this) >= kSyncOuts)
        return false;
    it->lifted = at;
    return true;
}

void SyncSet::clear_lifted(uint64_t at)
{
    outs.erase(std::remove_if(outs.begin(), outs.end(), [](const SyncOut& o) { return o.lifted; }), outs.end());
    for (SyncSince& s : since)
        s.stamp = at;
}

const SyncMember* SyncGroup::live(const WebKey& key) const { return at_key(members, key); }

const SyncMember* SyncGroup::maker(uint64_t unit) const
{
    const SyncMember* one = nullptr;
    for (const SyncMember& m : members)
        if (unit && m.set.unit == unit) {
            if (one)
                return nullptr;
            one = &m;
        }
    return one;
}

SyncKnew SyncGroup::knows(const WebKey& me) const
{
    return mode == SyncMode::Fill   ? SyncKnew::Fill
           : mode == SyncMode::Sync ? SyncKnew::Sync
           : primary == me          ? SyncKnew::Me
                                    : SyncKnew::Other;
}

uint64_t SyncGroup::highest() const
{
    uint64_t v = stamp;
    for (const SyncMember& m : members)
        v = std::max({v, top_of(m), top_of(m.set)});
    for (const SyncGone& x : left)
        v = std::max(v, x.removed);
    return v;
}

std::string sync_set_bytes(const SyncSet& s)
{
    SyncPack o;
    put_set(o, s);
    return std::move(o.b);
}

bool sync_group_bytes(const SyncGroup& g, std::string& out)
{
    SyncPack o;
    o.raw(g.id.data(), g.id.size());
    o.u8((uint8_t)g.mode);
    o.raw(g.primary.data(), g.primary.size());
    o.u64(g.stamp);
    o.u8((uint8_t)g.members.size());
    for (const SyncMember& m : g.members) {
        o.raw(m.key.data(), m.key.size());
        o.u64(m.admitted);
        o.u64(m.named);
        o.str(m.name);
        o.str(m.board);
        o.u8(m.set.stamp != 0);
        if (m.set.stamp)
            put_set(o, m.set);
    }
    o.u8((uint8_t)g.left.size());
    for (const SyncGone& x : g.left) {
        o.raw(x.key.data(), x.key.size());
        o.u64(x.removed);
    }
    if (o.b.size() > kSyncGroupMax)
        return false;
    out = std::move(o.b);
    return true;
}

bool sync_group_parse(const std::string& b, SyncGroup& out)
{
    SyncUnpack r(b);
    SyncGroup g;
    if (b.size() > kSyncGroupMax)
        return false;
    r.raw(g.id.data(), g.id.size());
    uint8_t mode = r.u8();
    r.ok = r.ok && mode <= (uint8_t)SyncMode::Primary;
    g.mode = (SyncMode)mode;
    r.raw(g.primary.data(), g.primary.size());
    g.stamp = r.u64();
    size_t n = r.u8();
    r.ok = r.ok && n <= kSyncMembers;
    for (size_t i = 0; r.ok && i < n; i++) {
        SyncMember m;
        r.raw(m.key.data(), m.key.size());
        m.admitted = r.u64();
        m.named = r.u64();
        m.name = r.str(kSyncNameMax);
        m.board = r.str(kSyncBoardMax);
        r.ok = r.ok && m.admitted && (g.members.empty() || g.members.back().key < m.key) &&
               web_clean(m.name, kSyncNameMax) == m.name && web_clean(m.board, kSyncBoardMax) == m.board;
        uint8_t set = r.u8();
        r.ok = r.ok && set <= 1;
        if (r.ok && set)
            take_set(r, m.set);
        g.members.push_back(std::move(m));
    }
    n = r.u8();
    r.ok = r.ok && n <= kSyncLeft;
    for (size_t i = 0; r.ok && i < n; i++) {
        SyncGone x;
        r.raw(x.key.data(), x.key.size());
        x.removed = r.u64();
        r.ok = r.ok && x.removed && (g.left.empty() || g.left.back().key < x.key) && !g.live(x.key);
        g.left.push_back(x);
    }
    if (!r.done())
        return false;
    out = std::move(g);
    return true;
}

void SyncRecord::settle(SyncGroup& g) const
{
    for (SyncMember& m : g.members) {
        if (m.key == me_)
            m.set = own_;
        else if (m.set.stamp < m.admitted)
            m.set = SyncSet{};
        if (m.named < m.admitted) {
            m.named = 0;
            m.name.clear();
            m.board.clear();
        }
    }
    std::sort(g.members.begin(), g.members.end(), [](const SyncMember& a, const SyncMember& b) {
        return std::tie(a.admitted, a.key) < std::tie(b.admitted, b.key);
    });
    if (g.members.size() > kSyncMembers)
        g.members.resize(kSyncMembers);
    std::sort(g.left.begin(), g.left.end(), [](const SyncGone& a, const SyncGone& b) {
        return std::tie(b.removed, b.key) < std::tie(a.removed, a.key);
    });
    if (g.left.size() > kSyncLeft)
        g.left.resize(kSyncLeft);
    auto by_key = [](const auto& a, const auto& b) { return a.key < b.key; };
    std::sort(g.members.begin(), g.members.end(), by_key);
    std::sort(g.left.begin(), g.left.end(), by_key);
}

void SyncRecord::start(const SyncGroupId& id)
{
    g_ = SyncGroup{};
    g_.id = id;
}

void SyncRecord::set_own(const SyncSet& s)
{
    own_ = s;
    settle(g_);
}

void SyncRecord::set_mode(SyncMode m, const WebKey& primary, uint64_t at)
{
    g_.mode = m;
    g_.primary = m == SyncMode::Primary ? primary : WebKey{};
    g_.stamp = at;
}

bool SyncRecord::admit(WebKey key, const std::string& name, const std::string& board, uint64_t at)
{
    SyncMember* m = at_key(g_.members, key);
    if (!at || (!m && g_.members.size() >= kSyncMembers))
        return false;
    if (!m) {
        g_.members.emplace_back();
        m = &g_.members.back();
        m->key = key;
    }
    m->admitted = m->named = at;
    m->name = web_clean(name, kSyncNameMax);
    m->board = web_clean(board, kSyncBoardMax);
    g_.left.erase(std::remove_if(g_.left.begin(), g_.left.end(), [&](const SyncGone& x) { return x.key == key; }),
                  g_.left.end());
    settle(g_);
    return true;
}

bool SyncRecord::remove(WebKey key, uint64_t at)
{
    const SyncMember* m = g_.live(key);
    if (!m || at <= m->admitted)
        return false;
    g_.members.erase(g_.members.begin() + (m - g_.members.data()));
    g_.left.push_back({key, at});
    settle(g_);
    return true;
}

bool SyncRecord::merge(const SyncGroup& theirs, uint64_t limit, size_t& refused)
{
    if (g_.id != theirs.id)
        return false;
    SyncGroup g = g_;
    uint64_t seen = own_seen_;
    if (theirs.stamp > limit)
        refused++;
    else if (std::tie(theirs.stamp, theirs.mode, theirs.primary) > std::tie(g.stamp, g.mode, g.primary)) {
        g.stamp = theirs.stamp;
        g.mode = theirs.mode;
        g.primary = theirs.primary;
    }
    for (const SyncMember& t : theirs.members) {
        if (top_of(t) > limit) {
            refused++;
            continue;
        }
        SyncMember* m = at_key(g.members, t.key);
        if (!m) {
            g.members.emplace_back();
            m = &g.members.back();
            m->key = t.key;
        }
        m->admitted = std::max(m->admitted, t.admitted);
        if (std::tie(t.named, t.name, t.board) > std::tie(m->named, m->name, m->board)) {
            m->named = t.named;
            m->name = t.name;
            m->board = t.board;
        }
        if (t.key == me_) {
            if (top_of(t.set) <= limit)
                seen = std::max(seen, t.set.stamp);
            continue;
        }
        if (top_of(t.set) > limit)
            refused++;
        else if (t.set.stamp > m->set.stamp ||
                 (t.set.stamp && t.set.stamp == m->set.stamp && sync_set_bytes(t.set) > sync_set_bytes(m->set)))
            m->set = t.set;
    }
    for (const SyncGone& t : theirs.left) {
        if (t.removed > limit) {
            refused++;
            continue;
        }
        SyncGone* x = at_key(g.left, t.key);
        if (x)
            x->removed = std::max(x->removed, t.removed);
        else
            g.left.push_back(t);
    }
    for (size_t i = 0; i < g.left.size();) {
        const SyncMember* m = g.live(g.left[i].key);
        if (m && m->admitted > g.left[i].removed) {
            g.left.erase(g.left.begin() + (ptrdiff_t)i);
            continue;
        }
        if (m)
            g.members.erase(g.members.begin() + (m - g.members.data()));
        i++;
    }
    settle(g);
    std::string b;
    if (!sync_group_bytes(g, b))
        return false;
    g_ = std::move(g);
    own_seen_ = seen;
    return true;
}

bool SyncRecord::start_over(uint64_t limit, const std::function<bool(uint64_t&)>& stamp)
{
    std::vector<uint64_t*> at;
    auto set = [&at](SyncSet& s) {
        at.push_back(&s.stamp);
        for (SyncSince& x : s.since)
            at.push_back(&x.stamp);
        for (SyncLine& x : s.lines)
            at.push_back(&x.from);
        for (SyncOut& x : s.outs)
            at.push_back(&x.lifted);
    };
    SyncGroup g = g_;
    SyncSet own = own_;
    at.push_back(&g.stamp);
    for (SyncMember& m : g.members) {
        at.insert(at.end(), {&m.admitted, &m.named});
        set(m.set);
    }
    for (SyncGone& x : g.left)
        at.push_back(&x.removed);
    set(own);
    at.erase(std::remove_if(at.begin(), at.end(), [limit](const uint64_t* p) { return *p <= limit; }), at.end());
    std::sort(at.begin(), at.end(), [](const uint64_t* a, const uint64_t* b) { return *a < *b; });
    uint64_t was = 0, now = 0;
    for (uint64_t* p : at) {
        if (*p != was && !stamp(now))
            return false;
        was = *p;
        *p = now;
    }
    if (!stamp(now))
        return false;
    for (SyncSince& x : own.since)
        x.stamp = now;
    own.stamp = now;
    g_ = std::move(g);
    own_ = std::move(own);
    own_seen_ = 0;
    settle(g_);
    return true;
}

bool SyncRecord::stale() const
{
    const SyncMember* m = self();
    return m && (own_.stamp < m->admitted || own_.stamp < own_seen_ || own_.knew(~0ull) != g_.knows(me_));
}

SyncGot SyncRecord::load(const std::string& path, std::string& why)
{
    std::vector<uint8_t> v;
    SyncGot got = sync_file_read(path, kSyncGroupMagic, kSyncGroupMax + kSyncSetMax + 32, v, why);
    if (got != SyncGot::ok)
        return got;
    SyncUnpack r(v);
    std::string record = r.str(kSyncGroupMax);
    SyncGroup g;
    SyncSet own;
    bool set = r.u8();
    if (!r.ok || !sync_group_parse(record, g) || (set && !take_set(r, own)) || !r.done()) {
        why = "form";
        return SyncGot::bad;
    }
    g_ = std::move(g);
    own_ = std::move(own);
    settle(g_);
    return got;
}

bool SyncRecord::save(const std::string& path) const
{
    SyncPack o;
    std::string b;
    SyncGroup back;
    if (!sync_group_bytes(g_, b) || !sync_group_parse(b, back)) {
        errno = EINVAL;
        return false;
    }
    o.str(b);
    o.u8(own_.stamp != 0);
    if (own_.stamp)
        put_set(o, own_);
    return sync_file_write(path, kSyncGroupMagic, o.b);
}

}
