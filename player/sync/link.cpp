#include "link.h"

#include <algorithm>
#include <cstring>

#include "../lib/util.h"
#include "../link/webauth.h"
#include "bytes.h"

namespace fd {

namespace {

namespace m = proto::msg;
namespace tg = proto::tag;

constexpr size_t kCursorBytes = 10, kGroupBytes = kSyncGroups / 8;
uint32_t SyncCounts::* const kCounts[] = {
    &SyncCounts::add,          &SyncCounts::replace,       &SyncCounts::remove,         &SyncCounts::rename,
    &SyncCounts::lists_remove, &SyncCounts::marks_remove,  &SyncCounts::marks_replace,  &SyncCounts::fetched_remove,
    &SyncCounts::chosen,       &SyncCounts::eq,            &SyncCounts::settings,       &SyncCounts::differ,
    &SyncCounts::ask,          &SyncCounts::confirm,       &SyncCounts::clash,          &SyncCounts::held,
    &SyncCounts::no_room,      &SyncCounts::other_add};
constexpr size_t kCountBytes = sizeof kCounts / sizeof *kCounts * 8 + 8;

std::string cursor_bytes(const SyncCursor& c)
{
    SyncPack o;
    o.u8(c.source);
    o.u8(c.kind);
    o.u64(c.key);
    return o.b;
}

bool cursor_parse(const std::string& b, SyncCursor& c)
{
    SyncUnpack r(b);
    c.source = r.u8();
    c.kind = r.u8();
    c.key = r.u64();
    c.begun = true;
    return b.size() == kCursorBytes && r.done() && c.source < 3 && c.kind < kLogKinds;
}

bool body_of(const LinkFrame& f, uint8_t type, bool reply, LinkBody& b)
{
    bool is = f.flags & proto::flagReply;
    return f.type == type && is == reply && !(f.flags & proto::flagError) &&
           link_decode_frame(f, b) == LinkFault::None;
}

}

std::vector<uint8_t> sync_say_frame(const SyncSay& s, uint16_t seq)
{
    namespace t = tg::SYNC_STATE;
    LinkWriter w;
    w.u8(t::version, s.version).i64(t::wallMs, s.time.wall).u64(t::highest, s.time.highest).u64(t::unit, s.unit);
    w.u32(t::groupCrc, s.crc).u32(t::songs, s.songs).u32(t::run, s.run).u16(t::kinds, s.kinds).u16(t::can, s.can);
    w.flag(t::whole, s.whole).flag(t::full, s.full).flag(t::takes, s.takes);
    if (!s.waits.empty())
        w.str(t::waits, s.waits.substr(0, kSyncWaitsMax));
    if (s.summed) {
        SyncPack o;
        o.b.reserve(sizeof s.sums);
        for (uint64_t v : s.sums)
            o.u64(v);
        w.bytes(t::sums, o.b.data(), o.b.size());
    }
    return link_frame(m::SYNC_STATE, 0, seq, w.data());
}

bool sync_say_parse(const LinkFrame& f, SyncSay& out)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_STATE, false, b) || !b.has("version"))
        return false;
    SyncSay s;
    s.version = (uint8_t)b.u("version");
    s.time.wall = b.i("wallMs", -1);
    s.time.highest = b.u("highest");
    s.unit = b.u("unit");
    s.crc = (uint32_t)b.u("groupCrc");
    s.songs = (uint32_t)b.u("songs");
    s.run = (uint32_t)b.u("run");
    s.kinds = (uint16_t)b.u("kinds");
    s.can = b.has("can") ? (uint16_t)b.u("can") : s.kinds;
    s.whole = b.u("whole");
    s.full = b.u("full");
    s.takes = b.u("takes");
    s.waits = web_clean(b.str("waits"), kSyncWaitsMax);
    std::string sums = b.str("sums");
    s.summed = !sums.empty();
    if (!sync_time_ok(s.time) || !s.unit || (s.summed && (!s.run || sums.size() != sizeof s.sums)))
        return false;
    SyncUnpack r(sums);
    if (s.summed)
        for (uint64_t& v : s.sums)
            v = r.u64();
    out = s;
    return true;
}

std::vector<uint8_t> sync_group_frame(const std::string& record, uint16_t seq)
{
    LinkWriter w;
    w.bytes(tg::SYNC_GROUP::record, record.data(), record.size());
    return link_frame(m::SYNC_GROUP, 0, seq, w.data());
}

bool sync_group_body(const LinkFrame& f, std::string& record)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_GROUP, false, b))
        return false;
    record = b.str("record");
    return !record.empty() && record.size() <= kSyncGroupMax;
}

std::vector<uint8_t> sync_want_frame(const SyncWant& q, uint16_t seq)
{
    namespace t = tg::SYNC_LIST;
    std::string bits(kGroupBytes, '\0');
    for (size_t i = 0; i < q.groups.size() && i < kSyncGroups; i++)
        if (q.groups[i])
            bits[i / 8] = (char)(bits[i / 8] | 1 << i % 8);
    LinkWriter w;
    w.u32(t::run, q.run).bytes(t::groups, bits.data(), bits.size());
    if (q.from.begun)
        w.str(t::after, cursor_bytes(q.from));
    return link_frame(m::SYNC_LIST, 0, seq, w.data());
}

bool sync_want_parse(const LinkFrame& f, SyncWant& out)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_LIST, false, b))
        return false;
    SyncWant q;
    std::string bits = b.str("groups");
    q.run = (uint32_t)b.u("run");
    if (bits.size() != kGroupBytes || (b.has("after") && !cursor_parse(b.str("after"), q.from)))
        return false;
    q.groups.resize(kSyncGroups);
    for (size_t i = 0; i < kSyncGroups; i++)
        q.groups[i] = (uint8_t)bits[i / 8] >> i % 8 & 1;
    out = q;
    return true;
}

std::vector<uint8_t> sync_names_frame(uint32_t run, const SyncNames& names, uint16_t seq)
{
    SyncPack o;
    for (const auto& n : names) {
        o.u8((uint8_t)n.first);
        o.str(n.second);
    }
    LinkWriter w;
    w.u32(tg::SYNC_LIST::run, run).str(tg::SYNC_LIST::names, o.b);
    return link_frame(m::SYNC_LIST, 0, seq, w.data());
}

bool sync_names_parse(const LinkFrame& f, uint32_t& run, SyncNames& names)
{
    LinkBody b;
    names.clear();
    if (!body_of(f, m::SYNC_LIST, false, b) || !b.has("names"))
        return false;
    run = (uint32_t)b.u("run");
    std::string body = b.str("names");
    SyncUnpack r(body);
    while (r.ok && r.at < r.n) {
        LogKind kind = (LogKind)r.u8();
        std::string name = r.str(kLogNameMax);
        if ((kind != LogKind::File && kind != LogKind::Playlist) || names.size() == kSyncConfirmMax)
            return false;
        names.push_back({kind, std::move(name)});
    }
    return r.ok && !names.empty();
}

std::vector<uint8_t> sync_absent_frame(uint32_t run, const std::vector<bool>& absent, uint16_t seq)
{
    std::string bits((absent.size() + 7) / 8, '\0');
    for (size_t i = 0; i < absent.size(); i++)
        if (absent[i])
            bits[i / 8] = (char)(bits[i / 8] | 1 << i % 8);
    LinkWriter w;
    w.u32(tg::SYNC_LIST_reply::run, run).bytes(tg::SYNC_LIST_reply::absent, bits.data(), bits.size());
    return link_frame(m::SYNC_LIST, proto::flagReply, seq, w.data());
}

bool sync_absent_parse(const LinkFrame& f, size_t asked, uint32_t& run, std::vector<bool>& absent)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_LIST, true, b))
        return false;
    run = (uint32_t)b.u("run");
    absent.clear();
    if (!b.has("absent"))
        return true;
    std::string bits = b.str("absent");
    if (bits.size() != (asked + 7) / 8)
        return false;
    absent.assign(asked, false);
    for (size_t i = 0; i < asked; i++)
        absent[i] = (uint8_t)bits[i / 8] >> i % 8 & 1;
    return true;
}

std::vector<uint8_t> sync_list_frame(uint32_t run, const std::string& entries, const SyncCursor* next, uint16_t seq)
{
    namespace t = tg::SYNC_LIST_reply;
    LinkWriter w;
    w.u32(t::run, run).bytes(t::entries, entries.data(), entries.size());
    if (next)
        w.str(t::after, cursor_bytes(*next));
    return link_frame(m::SYNC_LIST, proto::flagReply, seq, w.data());
}

std::vector<uint8_t> sync_list_stale(uint32_t run, uint16_t seq)
{
    LinkWriter w;
    w.u32(tg::SYNC_LIST_reply::run, run);
    return link_frame(m::SYNC_LIST, proto::flagReply, seq, w.data());
}

bool sync_list_parse(const LinkFrame& f, SyncGot1& out)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_LIST, true, b))
        return false;
    SyncGot1 g;
    g.run = (uint32_t)b.u("run");
    g.stale = !b.has("entries");
    g.more = b.has("after");
    if (g.more && !cursor_parse(b.str("after"), g.next))
        return false;
    std::string body = b.str("entries");
    SyncUnpack r(body);
    while (r.ok && r.at < r.n) {
        SyncEntry e;
        uint8_t head = r.u8();
        e.state = (SyncState)(head & 3);
        e.at = (SyncAt)(head >> 2 & 3);
        e.whole = head >> 4 & 1;
        e.bare = head >> 5 & 1;
        if (head >> 6 || (e.bare && e.state != SyncState::Live) || e.at > SyncAt::Area || e.state == SyncState::None)
            return false;
        if (e.whole) {
            std::string raw = r.str(kLogEntryMax + 4);
            if (!r.ok || !log_parse(std::vector<uint8_t>(raw.begin(), raw.end()), e.e) ||
                (uint8_t)e.e.kind >= kLogKinds)
                return false;
            if ((e.state == SyncState::Gone) != bool(e.e.item.flags & kLogGone) || (e.bare && e.e.kind != LogKind::File))
                return false;
        } else {
            uint8_t kind = r.u8();
            e.e.key = r.u64();
            e.e.hlc = r.u64();
            e.e.origin = r.u64();
            if (kind >= kLogKinds || e.state != SyncState::Gone)
                return false;
            e.e.kind = (LogKind)kind;
        }
        g.entries.push_back(std::move(e));
    }
    if (!r.ok)
        return false;
    out = std::move(g);
    return true;
}

std::vector<uint8_t> sync_done_frame(const SyncCounts& n, uint32_t run, uint16_t seq)
{
    SyncPack o;
    for (auto c : kCounts)
        o.u64(n.*c);
    o.u64(n.bytes);
    LinkWriter w;
    w.bytes(tg::SYNC_DONE::counts, o.b.data(), o.b.size()).u32(tg::SYNC_DONE::run, run);
    return link_frame(m::SYNC_DONE, 0, seq, w.data());
}

bool sync_done_parse(const LinkFrame& f, SyncCounts& out, uint32_t& run)
{
    LinkBody b;
    if (!body_of(f, m::SYNC_DONE, false, b))
        return false;
    std::string s = b.str("counts");
    if (s.size() != kCountBytes)
        return false;
    SyncUnpack r(s);
    SyncCounts n;
    for (auto c : kCounts)
        n.*c = (uint32_t)std::min<uint64_t>(r.u64(), UINT32_MAX);
    n.bytes = r.u64();
    run = (uint32_t)b.u("run");
    out = n;
    return true;
}

bool sync_entry_pack(const SyncEntry& e, std::string& out)
{
    SyncPack o;
    o.u8((uint8_t)((uint8_t)e.state | (uint8_t)e.at << 2 | (e.whole ? 16 : 0) | (e.bare ? 32 : 0)));
    if (e.whole) {
        std::vector<uint8_t> b = log_bytes(e.e);
        if (b.empty() || b.size() > kLogEntryMax + 4)
            return false;
        o.str(std::string(b.begin(), b.end()));
    } else {
        o.u8((uint8_t)e.e.kind);
        o.u64(e.e.key);
        o.u64(e.e.hlc);
        o.u64(e.e.origin);
    }
    out += o.b;
    return true;
}

int sync_list_walk(const std::vector<SyncSource>& from, const SyncTable& mine, const std::vector<bool>& groups,
                   uint16_t kinds, SyncCursor& at, std::string& out)
{
    for (size_t s = at.source; s < from.size(); s++) {
        const SyncSource& src = from[s];
        for (uint8_t k = s == at.source ? at.kind : 0; k < kLogKinds; k++) {
            LogKind kind = (LogKind)k;
            bool on = at.begun && s == at.source && k == at.kind;
            if (!(kinds >> k & 1) || (kSyncKindsOwn >> k & 1) != (src.at == SyncAt::Own))
                continue;
            bool full = false;
            uint64_t last = on ? at.key : 0;
            int rc = src.walk(kind, last, !on, [&](const LogRec& r) {
                SyncEntry x;
                if (mine.entry(src.at, kind, r, x) && groups[sync_group_of(kind, x.e.key)] && mine.sends(x)) {
                    std::string one;
                    if (sync_entry_pack(x, one)) {
                        if (!out.empty() && out.size() + one.size() > kSyncListBytes) {
                            full = true;
                            return false;
                        }
                        out += one;
                    }
                }
                last = r.key;
                return true;
            });
            if (full) {
                at.begun = true;
                at.source = (uint8_t)s;
                at.kind = k;
                at.key = last;
                return 1;
            }
            if (rc != 0)
                return -1;
        }
    }
    return 0;
}

}
